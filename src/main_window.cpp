#include "main_window.h"

#include "language_codes.h"

#include "archive_scanner.h"
#include "book_details_panel.h"
#include "book_files.h"
#include "book_table_model.h"
#include "collection_insights.h"
#include "database_load_worker.h"
#include "genre_catalog.h"
#include "inpx_catalog.h"
#include "settings_dialog.h"
#include "text_catalog.h"

#include <limits>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCompleter>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QShowEvent>
#include <QSplitter>
#include <QToolButton>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>

namespace {

constexpr int kGenreSearchRole = Qt::UserRole + 2;

// Matches on kGenreSearchRole but inserts the visible label (QCompleter would otherwise put the
// hidden search text into the line edit when an item is highlighted or chosen).
class GenreCompleter : public QCompleter {
public:
    using QCompleter::QCompleter;
    QString pathFromIndex(const QModelIndex &index) const override
    {
        return index.data(Qt::DisplayRole).toString().trimmed();
    }
};

QString intToText(int value)
{
    return value > 0 ? QString::number(value) : QString();
}

int yearFromText(const QString &text)
{
    bool ok = false;
    const int value = text.trimmed().toInt(&ok);
    return ok && value > 0 ? value : 0;
}

QString sanitizeFileName(const QString &value)
{
    QString result = value.simplified();
    for (const QChar character : QStringLiteral("\\/:*?\"<>|")) {
        result.replace(character, QLatin1Char('_'));
    }
    // Keep names reasonably short for every file system.
    if (result.size() > 120) {
        result = result.left(120).trimmed();
    }
    return result.isEmpty() ? QStringLiteral("Unknown") : result;
}

QString megabytes(qint64 bytes)
{
    return QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 1);
}

// Scan progress window: Esc / the close button request a cancel instead of closing the
// dialog while worker threads are still running.
class ScanProgressDialog : public QDialog {
public:
    using QDialog::QDialog;
    std::function<void()> onCloseRequested;
    bool allowClose = false;

    void reject() override
    {
        if (allowClose) {
            QDialog::reject();
        } else if (onCloseRequested) {
            onCloseRequested();
        }
    }

protected:
    void closeEvent(QCloseEvent *event) override
    {
        if (allowClose) {
            QDialog::closeEvent(event);
            return;
        }
        event->ignore();
        if (onCloseRequested) {
            onCloseRequested();
        }
    }
};

} // namespace

// Runs `work` on a worker thread while a modal busy dialog is shown.
void runBusy(QWidget *parent, const QString &title, const QString &label, const std::function<void()> &work)
{
    QProgressDialog dialog(label, QString(), 0, 0, parent);
    dialog.setWindowTitle(title);
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setCancelButton(nullptr);
    dialog.setMinimumDuration(0);
    dialog.show();
    QEventLoop loop;
    QThread *thread = QThread::create(work);
    QObject::connect(thread, &QThread::finished, &loop, &QEventLoop::quit);
    thread->start();
    loop.exec();
    thread->wait();
    delete thread;
}

QString MainWindow::exportRelativePath(const QString &pathTemplate, const BookRecord &record)
{
    QString relativePath = pathTemplate;
    relativePath.replace(QStringLiteral("%authors"), sanitizeFileName(record.author));
    relativePath.replace(QStringLiteral("%author"), sanitizeFileName(record.authors.value(0, record.author)));
    relativePath.replace(QStringLiteral("%title"), sanitizeFileName(record.title));
    relativePath.replace(QStringLiteral("%genre"), sanitizeFileName(record.genres.value(0, record.genre)));
    relativePath.replace(QStringLiteral("%seqnum"),
                         record.seriesNumber > 0 ? QStringLiteral("%1").arg(record.seriesNumber, 2, 10, QLatin1Char('0'))
                                                 : QString());
    relativePath.replace(QStringLiteral("%series"), record.series.isEmpty() ? QString() : sanitizeFileName(record.series));
    relativePath.replace(QStringLiteral("%year"), intToText(record.yearOfPublication));
    relativePath.replace(QStringLiteral("%lang"), sanitizeFileName(record.language));
    relativePath.replace(QStringLiteral("%id"), record.libId);
    // Empty placeholders must not leave "//" or " .fb2" behind.
    relativePath.replace(QRegularExpression(QStringLiteral("/{2,}")), QStringLiteral("/"));
    relativePath = relativePath.trimmed();
    if (relativePath.startsWith(QLatin1Char('/'))) {
        relativePath.remove(0, 1);
    }
    if (relativePath.isEmpty()) {
        return QString();
    }
    if (!relativePath.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive)) {
        relativePath += QStringLiteral(".fb2");
    }
    return relativePath;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    buildUi();
    m_exportTemplate = m_settings.exportPathTemplate();
    m_settings.applyTheme(*qApp);
    retranslateUi();
    restoreUiState();
}

// ---- database creation / update --------------------------------------------------------

bool MainWindow::indexCollection(const QString &dbPath, const QString &archiveFolderInput, int threadCount,
                                 bool fullRebuild)
{
    const AppLanguage language = m_settings.language();
    if (archiveFolderInput.isEmpty() || !QDir(archiveFolderInput).exists()) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.invalid_create_db"), language));
        return false;
    }
    const QString archiveFolder = ArchiveScanner::canonicalDirectory(archiveFolderInput);
    const QString databaseFolder = QFileInfo(dbPath).absolutePath();
    if (!QDir(databaseFolder).exists() && !QDir().mkpath(databaseFolder)) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.db_open_failed"), language)
                                 .arg(QStringLiteral("Cannot create database folder.")));
        return false;
    }

    detachModel();
    m_database.close();
    QString errorMessage;
    if (!m_database.open(dbPath, &errorMessage)) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
        return false;
    }
    if (m_database.needsMigration()) {
        // An older database chosen as target: bring it to the current schema first.
        m_database.migrate(&errorMessage);
    }
    m_settings.setSqlitePath(dbPath);
    m_settings.setCollectionValue(m_settings.currentCollection(), QStringLiteral("libraryPath"), archiveFolder);
    m_lastLibraryDirectory = archiveFolder;
    if (m_database.databaseSetting(QStringLiteral("collectionName")).isEmpty()) {
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), &errorMessage);
    }

    const bool hasHistory = !m_database.archivePathOptions().isEmpty() || m_database.totalBookCount() > 0;
    if (!fullRebuild && hasHistory) {
        runIncrementalUpdate(archiveFolder, threadCount);
        return true;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const QStringList files = ArchiveScanner::listScannableFiles(archiveFolder);
    QApplication::restoreOverrideCursor();
    if (files.isEmpty()) {
        attachModel();
        updateStatus(Strings::text(QStringLiteral("message.scan_failed"), language));
        return true;
    }

    LibraryUpdater::Job job;
    job.libraryPath = archiveFolder;
    job.files = files;
    job.threadCount = threadCount;
    job.fullRebuild = true;
    runScan(job);
    return true;
}

void MainWindow::updateDatabase()
{
    const AppLanguage language = m_settings.language();
    if (!m_database.isOpen()) {
        QMessageBox::information(this, Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.no_open_db"), language));
        return;
    }
    const QString libraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
    if (libraryPath.isEmpty() || !QDir(libraryPath).exists()) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.library_missing"), language).arg(libraryPath));
        return;
    }
    runIncrementalUpdate(libraryPath, qMax(1, QThread::idealThreadCount()));
}

void MainWindow::runIncrementalUpdate(const QString &libraryPath, int threadCount, bool preselectRetry)
{
    const AppLanguage language = m_settings.language();
    const QString canonicalLibrary = ArchiveScanner::canonicalDirectory(libraryPath);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const int knownCount = int(m_database.knownFiles(canonicalLibrary).size());
    const IncrementalScanPlan plan = LibraryUpdater::plan(m_database, canonicalLibrary);
    QApplication::restoreOverrideCursor();

    if (plan.newFiles.isEmpty() && plan.changedFiles.isEmpty() && plan.retryFiles.isEmpty()
        && plan.missingFiles.isEmpty()) {
        attachModel();
        QMessageBox::information(this, Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.update_nothing"), language));
        return;
    }

    QDialog summary(this);
    summary.setWindowTitle(Strings::text(QStringLiteral("dialog.update_db"), language));
    auto *layout = new QVBoxLayout(&summary);
    auto *summaryLabel = new QLabel(Strings::text(QStringLiteral("message.update_summary"), language)
                                        .arg(canonicalLibrary)
                                        .arg(plan.newFiles.size())
                                        .arg(plan.changedFiles.size())
                                        .arg(plan.retryFiles.size())
                                        .arg(plan.missingFiles.size())
                                        .arg(plan.unchangedCount),
                                    &summary);
    summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(summaryLabel);

    auto *retryCheck = new QCheckBox(Strings::text(QStringLiteral("update.retry_failed"), language), &summary);
    retryCheck->setEnabled(!plan.retryFiles.isEmpty());
    retryCheck->setChecked(preselectRetry && !plan.retryFiles.isEmpty());
    retryCheck->setToolTip(plan.retryFiles.mid(0, 30).join(QLatin1Char('\n')));
    layout->addWidget(retryCheck);

    auto *removeCheck = new QCheckBox(Strings::text(QStringLiteral("update.remove_missing"), language), &summary);
    removeCheck->setEnabled(!plan.missingFiles.isEmpty());
    layout->addWidget(removeCheck);
    if (!plan.missingFiles.isEmpty()) {
        if (plan.missingFiles.size() * 2 > knownCount) {
            auto *warning = new QLabel(Strings::text(QStringLiteral("update.many_missing"), language), &summary);
            warning->setWordWrap(true);
            warning->setStyleSheet(QStringLiteral("color: #c0392b;"));
            layout->addWidget(warning);
        }
        removeCheck->setToolTip(plan.missingFiles.mid(0, 30).join(QLatin1Char('\n')));
    }

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &summary);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &summary, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &summary, &QDialog::reject);

    if (summary.exec() != QDialog::Accepted) {
        attachModel();
        return;
    }

    LibraryUpdater::Job job;
    job.libraryPath = canonicalLibrary;
    job.files = plan.newFiles + plan.changedFiles;
    if (retryCheck->isChecked()) {
        job.files << plan.retryFiles;
    }
    if (removeCheck->isChecked()) {
        job.removedRelativePaths = plan.missingFiles;
    }
    job.threadCount = threadCount;
    if (job.files.isEmpty() && job.removedRelativePaths.isEmpty()) {
        attachModel();
        updateStatus(Strings::text(QStringLiteral("message.no_changes"), language));
        return;
    }
    runScan(job);
}

void MainWindow::runScan(const LibraryUpdater::Job &job)
{
    const AppLanguage language = m_settings.language();
    if (m_backgroundUpdater) {
        // Automatic indexing of a watched folder is still writing: one writer at a time.
        QMessageBox::information(this, Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("watch.busy"), language));
        return;
    }
    detachModel();

    LibraryUpdater updater(&m_database);
    ScanProgressDialog dialog(this);
    dialog.setWindowTitle(Strings::text(QString::fromLatin1(job.fullRebuild ? "dialog.scan_progress" : "dialog.update_db"),
                                        language));
    dialog.setWindowModality(Qt::ApplicationModal);
    dialog.setMinimumWidth(680);

    auto *layout = new QVBoxLayout(&dialog);
    auto *statusLabel = new QLabel(Strings::text(QStringLiteral("message.scan_running"), language), &dialog);
    auto *progressBar = new QProgressBar(&dialog);
    auto *threadStatusLabel = new QLabel(&dialog);
    threadStatusLabel->setWordWrap(true);
    auto *buttonBox = new QDialogButtonBox(&dialog);
    QPushButton *stopButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.stop"), language),
                                                  QDialogButtonBox::ActionRole);
    QPushButton *cancelButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.cancel"), language),
                                                    QDialogButtonBox::RejectRole);
    stopButton->setToolTip(Strings::text(QStringLiteral("scan.stop_tooltip"), language));
    cancelButton->setToolTip(Strings::text(QStringLiteral("scan.cancel_tooltip"), language));
    layout->addWidget(statusLabel);
    layout->addWidget(progressBar);
    layout->addWidget(threadStatusLabel);
    layout->addWidget(buttonBox);

    QStringList threadLines;
    connect(&updater, &LibraryUpdater::progress, &dialog, [&](int done, int total) {
        progressBar->setRange(0, qMax(1, total));
        progressBar->setValue(done);
        statusLabel->setText(Strings::text(QStringLiteral("message.scan_progress"), language)
                                 .arg(done)
                                 .arg(total)
                                 .arg(QString()));
    });
    connect(&updater, &LibraryUpdater::threadProgress, &dialog,
            [&](int index, int done, int total, const QString &file) {
                while (threadLines.size() <= index) {
                    threadLines << QString();
                }
                threadLines[index] = Strings::text(QStringLiteral("message.thread_progress"), language)
                                         .arg(index + 1)
                                         .arg(done)
                                         .arg(total)
                                         .arg(QFileInfo(file).fileName());
                threadStatusLabel->setText(threadLines.join(QLatin1Char('\n')));
            });
    connect(&updater, &LibraryUpdater::stage, &dialog, [&](const QString &stage, int done, int total) {
        stopButton->setEnabled(false);
        cancelButton->setEnabled(false);
        threadStatusLabel->clear();
        statusLabel->setText(stageText(stage, done, total));
        progressBar->setRange(0, total);
        progressBar->setValue(done);
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    });

    LibraryUpdater::Summary summary;
    connect(&updater, &LibraryUpdater::finished, &dialog, [&](const LibraryUpdater::Summary &result) {
        summary = result;
        dialog.allowClose = true;
        dialog.accept();
    });

    connect(stopButton, &QPushButton::clicked, &dialog, [&]() {
        stopButton->setEnabled(false);
        updater.requestStop();
    });
    const auto requestCancel = [&]() {
        stopButton->setEnabled(false);
        cancelButton->setEnabled(false);
        updater.requestCancel();
    };
    connect(cancelButton, &QPushButton::clicked, &dialog, requestCancel);
    dialog.onCloseRequested = requestCancel;

    QString errorMessage;
    if (!updater.start(job, &errorMessage)) {
        attachModel();
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
        return;
    }
    progressBar->setRange(0, qMax(1, updater.totalFiles()));
    dialog.exec();

    if (!summary.error.isEmpty()) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(summary.error));
    } else if (summary.canceled) {
        updateStatus(Strings::text(QStringLiteral("message.scan_canceled"), language));
    } else if (job.fullRebuild) {
        updateStatus(Strings::text(QStringLiteral("message.db_created"), language).arg(summary.books));
    } else {
        updateStatus(Strings::text(QStringLiteral("message.db_updated"), language)
                         .arg(summary.books)
                         .arg(summary.files)
                         .arg(summary.removed));
    }

    m_lastLibraryDirectory = job.libraryPath;
    applyDatabaseSettings(m_database.databasePath());
    attachModel();

    if (!summary.warnings.isEmpty() && !summary.canceled) {
        const int shown = 50;
        QString text = summary.warnings.mid(0, shown).join(QStringLiteral("\n"));
        if (summary.warnings.size() > shown) {
            text += QStringLiteral("\n… (+%1)").arg(summary.warnings.size() - shown);
        }
        QMessageBox box(QMessageBox::Warning, Strings::text(QStringLiteral("app.title"), language),
                        Strings::text(QStringLiteral("message.scan_warning"), language).arg(summary.warnings.size()),
                        QMessageBox::Ok, this);
        box.setInformativeText(text);
        box.setDetailedText(summary.warnings.join(QStringLiteral("\n")));
        box.exec();
    }
}

// ---- INPX / maintenance -----------------------------------------------------------------

void MainWindow::importFromInpx()
{
    const AppLanguage language = m_settings.language();
    const QString startDir = m_lastLibraryDirectory.isEmpty() ? QDir::homePath() : QFileInfo(m_lastLibraryDirectory).absolutePath();
    const QString inpxPath = QFileDialog::getOpenFileName(this, Strings::text(QStringLiteral("dialog.select_inpx"), language),
                                                          startDir, QStringLiteral("INPX (*.inpx)"));
    if (inpxPath.isEmpty()) {
        return;
    }
    const QString libraryPath = QFileDialog::getExistingDirectory(
        this, Strings::text(QStringLiteral("dialog.select_library"), language),
        m_lastLibraryDirectory.isEmpty() ? QFileInfo(inpxPath).absolutePath() : m_lastLibraryDirectory);
    if (libraryPath.isEmpty()) {
        return;
    }
    const QString dbPath = QFileDialog::getSaveFileName(
        this, Strings::text(QStringLiteral("dialog.select_db"), language),
        m_database.databasePath().isEmpty() ? QDir::home().filePath(QStringLiteral("libkeeper.sqlite")) : m_database.databasePath(),
        QStringLiteral("SQLite Database (*.sqlite *.db)"), nullptr, QFileDialog::DontConfirmOverwrite);
    if (dbPath.isEmpty()) {
        return;
    }
    if (QFileInfo::exists(dbPath)
        && QMessageBox::question(this, Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.inpx_replace"), language).arg(dbPath))
            != QMessageBox::Yes) {
        return;
    }

    detachModel();
    QString errorMessage;
    if (!m_database.open(dbPath, &errorMessage)
        || (m_database.needsMigration() && !m_database.migrate(&errorMessage))) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
        return;
    }

    QProgressDialog progress(Strings::text(QStringLiteral("message.inpx_loading"), language), QString(), 0, 0, this);
    progress.setWindowModality(Qt::ApplicationModal);
    progress.setCancelButton(nullptr);
    progress.setMinimumDuration(0);
    progress.setMinimumWidth(520);
    progress.show();
    QApplication::processEvents();

    InpxCatalog catalog;
    bool ok = false;
    runBusy(this, Strings::text(QStringLiteral("tools.import_inpx"), language),
            Strings::text(QStringLiteral("message.inpx_loading"), language),
            [&]() { ok = catalog.load(inpxPath, &errorMessage); });
    int imported = 0;
    if (ok) {
        ok = Inpx::importToDatabase(catalog, m_database, libraryPath, &imported, &errorMessage, [&](int done, int total) {
            progress.setRange(0, total);
            progress.setValue(done);
            progress.setLabelText(Strings::text(QStringLiteral("message.inpx_importing"), language).arg(done).arg(total));
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        });
    }
    if (ok) {
        if (m_database.databaseSetting(QStringLiteral("collectionName")).isEmpty()) {
            m_database.setDatabaseSetting(QStringLiteral("collectionName"),
                                          catalog.collectionName().isEmpty() ? QFileInfo(libraryPath).fileName()
                                                                             : catalog.collectionName(),
                                          &errorMessage);
        }
        ok = m_database.migrate(&errorMessage, [&](const QString &stage, int done, int total) {
            progress.setRange(0, total);
            progress.setValue(done);
            progress.setLabelText(stageText(stage, done, total));
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        });
    }
    progress.close();

    m_settings.setSqlitePath(dbPath);
    m_lastLibraryDirectory = ArchiveScanner::canonicalDirectory(libraryPath);
    applyDatabaseSettings(dbPath);
    attachModel();
    if (!ok) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
        return;
    }
    updateStatus(Strings::text(QStringLiteral("message.inpx_imported"), language).arg(imported));
}

void MainWindow::verifyAgainstInpx()
{
    const AppLanguage language = m_settings.language();
    if (!m_database.isOpen()) {
        QMessageBox::information(this, Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.no_open_db"), language));
        return;
    }
    const QString libraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
    if (libraryPath.isEmpty() || !QDir(libraryPath).exists()) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.library_missing"), language).arg(libraryPath));
        return;
    }
    const QString inpxPath = QFileDialog::getOpenFileName(this, Strings::text(QStringLiteral("dialog.select_inpx"), language),
                                                          QFileInfo(libraryPath).absolutePath(), QStringLiteral("INPX (*.inpx)"));
    if (inpxPath.isEmpty()) {
        return;
    }

    // Separate connection so the work can run off the GUI thread.
    const QString dbPath = m_database.databasePath();
    InpxCatalog catalog;
    InpxVerifyReport report;
    QString errorMessage;
    bool ok = false;
    std::atomic<int> done{0};
    std::atomic<int> total{0};
    QProgressDialog progress(Strings::text(QStringLiteral("message.inpx_verifying"), language).arg(0).arg(0), QString(),
                             0, 0, this);
    progress.setWindowModality(Qt::ApplicationModal);
    progress.setCancelButton(nullptr);
    progress.setMinimumDuration(0);
    progress.setMinimumWidth(520);
    progress.show();

    QEventLoop loop;
    QTimer poll;
    poll.setInterval(200);
    connect(&poll, &QTimer::timeout, &progress, [&]() {
        progress.setRange(0, total.load());
        progress.setValue(done.load());
        progress.setLabelText(Strings::text(QStringLiteral("message.inpx_verifying"), language)
                                  .arg(done.load())
                                  .arg(total.load()));
    });
    QThread *thread = QThread::create([&]() {
        if (!catalog.load(inpxPath, &errorMessage)) {
            return;
        }
        BookDatabase database;
        if (!database.open(dbPath, &errorMessage)) {
            return;
        }
        report = Inpx::verify(catalog, database, libraryPath, [&](int d, int t) {
            done = d;
            total = t;
        });
        ok = true;
    });
    connect(thread, &QThread::finished, &loop, &QEventLoop::quit);
    poll.start();
    thread->start();
    loop.exec();
    thread->wait();
    delete thread;
    poll.stop();
    progress.close();

    if (!ok) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language), errorMessage);
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(Strings::text(QStringLiteral("tools.verify_inpx"), language));
    dialog.resize(760, 560);
    auto *layout = new QVBoxLayout(&dialog);
    auto *header = new QLabel(QStringLiteral("%1 (%2)").arg(catalog.collectionName(), catalog.version()), &dialog);
    auto *text = new QPlainTextEdit(report.toText(), &dialog);
    text->setReadOnly(true);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(header);
    layout->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QPushButton *saveButton = buttons->addButton(Strings::text(QStringLiteral("inpx.save_report"), language),
                                                QDialogButtonBox::ActionRole);
    const QStringList rescan = report.archivesToRescan();
    QPushButton *rescanButton = buttons->addButton(
        Strings::text(QStringLiteral("inpx.rescan"), language).arg(rescan.size()), QDialogButtonBox::AcceptRole);
    rescanButton->setEnabled(!rescan.isEmpty());
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(rescanButton, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(saveButton, &QPushButton::clicked, &dialog, [&]() {
        const QString path = QFileDialog::getSaveFileName(&dialog, QString(),
                                                          QDir::home().filePath(QStringLiteral("libkeeper-inpx-report.txt")));
        QSaveFile file(path);
        if (!path.isEmpty() && file.open(QIODevice::WriteOnly)) {
            file.write(report.toText(1000000).toUtf8());
            file.commit();
        }
    });

    if (dialog.exec() == QDialog::Accepted && !rescan.isEmpty()) {
        if (!m_database.markFilesForRetry(rescan, &errorMessage)) {
            QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language), errorMessage);
            return;
        }
        runIncrementalUpdate(libraryPath, qMax(1, QThread::idealThreadCount()), true);
    }
}

void MainWindow::compactDatabase()
{
    const AppLanguage language = m_settings.language();
    if (!m_database.isOpen()) {
        return;
    }
    const QString dbPath = m_database.databasePath();
    const qint64 before = QFileInfo(dbPath).size();
    detachModel();
    m_model->setAsyncDatabasePath(QString());
    m_database.close();

    QString errorMessage;
    bool ok = false;
    runBusy(this, Strings::text(QStringLiteral("tools.compact"), language),
            Strings::text(QStringLiteral("message.compacting"), language), [&]() {
                BookDatabase database;
                ok = database.open(dbPath, &errorMessage) && database.vacuum(&errorMessage);
            });

    m_database.open(dbPath, &errorMessage);
    attachModel();
    if (!ok) {
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), language), errorMessage);
        return;
    }
    updateStatus(Strings::text(QStringLiteral("message.compact_done"), language)
                     .arg(megabytes(before), megabytes(QFileInfo(dbPath).size())));
}

// ---- open / load ---------------------------------------------------------------------------

void MainWindow::openDatabase()
{
    const QString dbPath = QFileDialog::getOpenFileName(
        this, Strings::text(QStringLiteral("dialog.select_db"), m_settings.language()), m_settings.sqlitePath(),
        QStringLiteral("SQLite Database (*.sqlite *.db)"));
    if (!dbPath.isEmpty()) {
        openDatabaseAsCollection(dbPath);
    }
}

void MainWindow::applyDatabaseSettings(const QString &dbPath)
{
    m_settings.setSqlitePath(dbPath);
    if (m_database.databaseSetting(QStringLiteral("collectionName")).isEmpty()) {
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), nullptr);
    }

    const QString absoluteLibraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
    if (!absoluteLibraryPath.isEmpty()) {
        m_lastLibraryDirectory = absoluteLibraryPath;
        m_settings.setCollectionValue(m_settings.currentCollection(), QStringLiteral("libraryPath"), absoluteLibraryPath);
    }
    // Another collection with the same database or library folder: warn now (they are never
    // shown together; openExtraCollections hides the conflicting one).
    QStringList conflicts;
    for (const QString &id : m_settings.collectionIds()) {
        const QString conflict = collectionConflict(m_settings.currentCollection(), id);
        if (!conflict.isEmpty()) {
            conflicts << conflict;
        }
    }
    if (!conflicts.isEmpty()) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), m_settings.language()),
                             conflicts.join(QStringLiteral("\n\n")));
    }

    const QString storedTemplate = m_database.databaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate());
    m_settings.setExportPathTemplate(storedTemplate);
    m_exportTemplate = storedTemplate;
    if (m_settings.exportFolder().isEmpty() && !m_lastLibraryDirectory.isEmpty()) {
        m_settings.setExportFolder(QDir(m_lastLibraryDirectory).filePath(QStringLiteral("export")));
    }
}

void MainWindow::loadSavedDatabase()
{
    if (m_settings.sqlitePath().isEmpty() || !QFileInfo::exists(m_settings.sqlitePath())) {
        updateBooksInViewStatus();
        return;
    }
    startDatabaseLoad(m_settings.sqlitePath());
}

void MainWindow::startDatabaseLoad(const QString &databasePath)
{
    if (m_loadingProgressDialog) {
        return;  // a load is already running
    }

    detachModel();
    m_database.close();
    m_pendingDatabasePath = databasePath;

    const QString databaseFileName = QFileInfo(databasePath).fileName();
    auto *progressDialog = new QProgressDialog(this);
    m_loadingProgressDialog = progressDialog;
    progressDialog->setWindowTitle(Strings::text(QStringLiteral("dialog.loading_db"), m_settings.language()));
    progressDialog->setLabelText(Strings::text(QStringLiteral("message.loading_database"), m_settings.language()).arg(databaseFileName));
    progressDialog->setWindowModality(Qt::ApplicationModal);
    progressDialog->setCancelButton(nullptr);
    progressDialog->setAutoClose(false);
    progressDialog->setMinimumDuration(0);
    progressDialog->setMinimumWidth(520);
    progressDialog->setRange(0, 0);
    progressDialog->show();

    auto *thread = new QThread(this);
    auto *worker = new DatabaseLoadWorker(databasePath);
    worker->moveToThread(thread);
    connect(thread, &QThread::started, worker, &DatabaseLoadWorker::start);
    connect(worker, &DatabaseLoadWorker::loadFinished, this, &MainWindow::onDatabaseLoadFinished, Qt::QueuedConnection);
    connect(worker, &DatabaseLoadWorker::loadFinished, thread, &QThread::quit, Qt::QueuedConnection);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    connect(worker, &DatabaseLoadWorker::progressUpdated, this,
            [this, databaseFileName](const QString &stage, int processed, int total) {
                if (!m_loadingProgressDialog) {
                    return;
                }
                m_loadingProgressDialog->setRange(0, total);
                m_loadingProgressDialog->setValue(qBound(0, processed, qMax(total, 0)));
                m_loadingProgressDialog->setLabelText(
                    Strings::text(QStringLiteral("message.migrating_database"), m_settings.language())
                        .arg(databaseFileName, stageText(stage, processed, total)));
            },
            Qt::QueuedConnection);
    thread->start();
}

void MainWindow::onDatabaseLoadFinished(const QString &workerError)
{
    if (m_loadingProgressDialog) {
        m_loadingProgressDialog->close();
        m_loadingProgressDialog->deleteLater();
        m_loadingProgressDialog = nullptr;
    }

    QString errorMessage = workerError;
    if (errorMessage.isEmpty() && !m_database.open(m_pendingDatabasePath, &errorMessage) && errorMessage.isEmpty()) {
        errorMessage = QStringLiteral("unknown error");
    }
    if (!errorMessage.isEmpty()) {
        m_database.close();
        detachModel();
        QMessageBox::critical(this, Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        updateBooksInViewStatus();
        return;
    }
    applyDatabaseSettings(m_pendingDatabasePath);
    attachModel();
    checkLibraryLocation();

    // Debug aid: LIBKEEPER_SCREENSHOT=/path/shot.png saves the window once loaded and quits.
    const QString screenshot = qEnvironmentVariable("LIBKEEPER_SCREENSHOT");
    if (!screenshot.isEmpty()) {
        const int delay = qEnvironmentVariableIntValue("LIBKEEPER_SCREENSHOT_DELAY");
        QTimer::singleShot(delay > 0 ? delay : 2500, this, [this, screenshot]() {
            m_tableView->setCurrentIndex(
                m_model->index(qEnvironmentVariableIntValue("LIBKEEPER_SCREENSHOT_ROW"), BookDatabase::TitleColumn));
            QTimer::singleShot(1500, this, [this, screenshot]() {
                grab().save(screenshot);
                QApplication::quit();
            });
        });
    }
}

void MainWindow::attachModel()
{
    if (!m_database.isOpen()) {
        detachModel();
        return;
    }
    m_model->setAsyncDatabasePath(m_database.databasePath());
    openExtraCollections();
    m_model->setDatabase(&m_database);
    m_detailsPanel->setDatabase(&m_database);
    populateGenreCombo();
    populateLanguageCombo();
    populateGroupCombo();
    populateFolderCombo();
    applyFilters();
    updateBooksInViewStatus();
}

void MainWindow::detachModel()
{
    m_model->setDatabase(nullptr);  // first: no query runs on the remaining collections
    closeExtraCollections();
    if (m_detailsPanel) {
        m_detailsPanel->setDatabase(nullptr);
    }
    updateBooksInViewStatus();
}

void MainWindow::populateLanguageCombo()
{
    // Every shown collection added up; spelling variants folded into the shortest code they
    // contain ("rus", "ru-ru" into "ru"), as the filter matches part of the language.
    QHash<QString, int> counts;
    for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
        const BookDatabase *database = databaseAt(slot);
        if (database && database->isOpen()) {
            for (const auto &[code, count] : database->languageCounts()) {
                counts[LanguageCodes::canonical(code)] += count;  // "sp" → "es", "ру" → "ru"…
            }
        }
    }
    QStringList codes = counts.keys();
    std::sort(codes.begin(), codes.end(), [](const QString &a, const QString &b) {
        return a.size() != b.size() ? a.size() < b.size() : a < b;
    });
    QList<QPair<QString, int>> languages;
    for (const QString &code : std::as_const(codes)) {
        auto parent = std::find_if(languages.begin(), languages.end(), [&](const QPair<QString, int> &kept) {
            return kept.first.size() >= 2 && code.contains(kept.first);
        });
        if (parent != languages.end()) {
            parent->second += counts.value(code);
        } else {
            languages << qMakePair(code, counts.value(code));
        }
    }
    std::stable_sort(languages.begin(), languages.end(),
                     [](const auto &a, const auto &b) { return a.second > b.second; });

    const QLocale locale;
    const QString text = m_languageFilterEdit->text();
    const QSignalBlocker comboBlocker(m_languageCombo);
    const QSignalBlocker editBlocker(m_languageFilterEdit);
    m_languageCombo->clear();
    m_languageCombo->addItem(Strings::text(QStringLiteral("filter.language_all"), m_settings.language()), QString());
    for (const auto &[code, count] : std::as_const(languages)) {
        const QLocale named(code);
        const bool known = named.language() != QLocale::C
                           && QLocale::languageToCode(named.language()).compare(code.section(QLatin1Char('-'), 0, 0), Qt::CaseInsensitive) == 0;
        // Qt names the default territory's variant ("American English", "español de España").
        static const QHash<QString, QString> plainNames{{QStringLiteral("en"), QStringLiteral("English")},
                                                        {QStringLiteral("es"), QStringLiteral("español")},
                                                        {QStringLiteral("pt"), QStringLiteral("português")},
                                                        {QStringLiteral("zh"), QStringLiteral("中文")}};
        const QString name = plainNames.value(code, named.nativeLanguageName());
        const QString label = known ? QStringLiteral("%1 — %2 (%3)").arg(code, name, locale.toString(count))
                                    : QStringLiteral("%1 (%2)").arg(code, locale.toString(count));
        m_languageCombo->addItem(label, code);
    }
    m_languageCombo->setCurrentIndex(-1);
    m_languageCombo->setEditText(text);
    m_languageCombo->view()->setMinimumWidth(m_languageCombo->view()->sizeHintForColumn(0) + 32);
}

void MainWindow::populateGenreCombo()
{
    const AppLanguage language = m_settings.language();
    const QString currentText = m_genreCombo->currentText();
    const QString currentCode = m_genreCombo->currentData().toString();

    // Two levels like MyHomeLib/Libruks: "Детективы и триллеры — все (59 475)" selects every
    // code of the category; the single codes follow, indented.
    struct Item {
        QString code;
        QString label;
    };
    QHash<QString, QList<Item>> byCategory;
    QHash<QString, QStringList> codesByCategory;
    const QLocale locale;
    // Counts of every shown collection added up.
    QHash<QString, int> codeCounts;
    QStringList codeOrder;
    QHash<QString, int> categoryCounts;
    for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
        const BookDatabase *database = databaseAt(slot);
        if (!database || !database->isOpen()) {
            continue;
        }
        for (const auto &[code, count] : database->genreCounts()) {
            if (!codeCounts.contains(code)) {
                codeOrder << code;
            }
            codeCounts[code] += count;
        }
        const QHash<QString, int> counts =
            database->genreGroupCounts([](const QString &code) { return GenreCatalog::categoryKey(code); });
        for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
            categoryCounts[it.key()] += it.value();
        }
    }
    for (const QString &code : std::as_const(codeOrder)) {
        const QString key = GenreCatalog::categoryKey(code);
        const QString name = GenreCatalog::displayName(code, language);
        byCategory[key] << Item{code, QStringLiteral("%1 (%2)").arg(name, locale.toString(codeCounts.value(code)))};
        codesByCategory[key] << code;
    }
    QStringList keys = byCategory.keys();
    const QString other = QStringLiteral("Other");
    std::sort(keys.begin(), keys.end(), [&](const QString &a, const QString &b) {
        if ((a == other) != (b == other)) {
            return b == other;  // "Other" last
        }
        return QString::localeAwareCompare(GenreCatalog::categoryNameForKey(a, language),
                                           GenreCatalog::categoryNameForKey(b, language)) < 0;
    });

    const QSignalBlocker blocker(m_genreCombo);
    m_genreCombo->clear();
    m_genreCombo->addItem(Strings::text(QStringLiteral("filter.genre_all"), language), QString());
    QFont bold = m_genreCombo->font();
    bold.setBold(true);
    for (const QString &key : std::as_const(keys)) {
        QList<Item> items = byCategory.value(key);
        std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
            return QString::localeAwareCompare(a.label, b.label) < 0;
        });
        m_genreCombo->addItem(Strings::text(QStringLiteral("filter.genre_category"), language)
                                  .arg(GenreCatalog::categoryNameForKey(key, language),
                                       locale.toString(categoryCounts.value(key))),
                              QStringLiteral("cat:") + key);
        const int header = m_genreCombo->count() - 1;
        m_genreCombo->setItemData(header, codesByCategory.value(key), Qt::UserRole + 1);
        m_genreCombo->setItemData(header, bold, Qt::FontRole);
        m_genreCombo->setItemData(header, GenreCatalog::categorySearchText(key), kGenreSearchRole);
        for (const Item &item : std::as_const(items)) {
            m_genreCombo->addItem(QStringLiteral("    ") + item.label, item.code);
            m_genreCombo->setItemData(m_genreCombo->count() - 1, item.code, Qt::ToolTipRole);
            m_genreCombo->setItemData(m_genreCombo->count() - 1,
                                      GenreCatalog::searchText(item.code) + QLatin1Char('\n')
                                          + BookDatabase::searchKey(item.label),
                                      kGenreSearchRole);
        }
    }
    const int index = currentCode.isEmpty() ? -1 : m_genreCombo->findData(currentCode);
    if (index > 0) {
        m_genreCombo->setCurrentIndex(index);
    } else {
        m_genreCombo->setCurrentIndex(0);
        if (!currentText.isEmpty() && currentText != m_genreCombo->itemText(0)) {
            m_genreCombo->setEditText(currentText);
        } else {
            m_genreCombo->setEditText(QString());
        }
    }
}

// ---- export ---------------------------------------------------------------------------------

void MainWindow::exportSelectedBooks()
{
    const QSet<int> checked = m_model->checkedIds();
    if (checked.isEmpty() || !m_database.isOpen()) {
        updateStatus(Strings::text(QStringLiteral("message.nothing_selected"), m_settings.language()));
        return;
    }
    // An e-reader or phone is connected: export to it or to the export folder.
    if (!m_devices.isEmpty()) {
        QMenu menu(this);
        QAction *toFolder = menu.addAction(tr2("device.export_to_folder")
                                               .arg(QDir::toNativeSeparators(m_settings.exportFolder())));
        QList<QPair<QAction *, ReaderDevice>> targets;
        for (const ReaderDevice &device : std::as_const(m_devices)) {
            targets.append({menu.addAction(tr2("device.export_to").arg(device.name)), device});
        }
        QAction *chosen = menu.exec(m_exportButton->mapToGlobal(QPoint(0, m_exportButton->height())));
        if (!chosen) {
            return;
        }
        for (const auto &target : std::as_const(targets)) {
            if (chosen == target.first) {
                sendBooksToDevice(target.second, markedBooks());
                return;
            }
        }
        if (chosen != toFolder) {
            return;
        }
    }
    QVector<int> ids(checked.cbegin(), checked.cend());
    std::sort(ids.begin(), ids.end());
    exportBooks(ids, m_settings.exportFormat());
}

void MainWindow::exportBooks(const QVector<int> &ids, const QString &format)
{
    const AppLanguage language = m_settings.language();
    const QString exportFolder = m_settings.exportFolder();
    if (exportFolder.isEmpty() || !QDir().mkpath(exportFolder)) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.no_export_folder"), language));
        return;
    }
    if (ids.isEmpty() || !m_database.isOpen()) {
        updateStatus(Strings::text(QStringLiteral("message.nothing_selected"), language));
        return;
    }
    if (BookFiles::needsConverter(format) && !BookFiles::converterAvailable(m_settings.converterCommand())) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.no_converter"), language)
                                 .arg(m_settings.converterCommand()));
        return;
    }

    struct Shared {
        std::atomic<int> processed{0};
        std::atomic<bool> cancel{false};
        QSet<int> exportedIds;
        QStringList failures;
    };
    auto shared = std::make_shared<Shared>();
    // Ids are global (BookTableModel): the slot says which collection's database to use.
    QStringList dbPaths;
    for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
        const BookDatabase *database = databaseAt(slot);
        dbPaths << (database ? database->databasePath() : QString());
    }
    const QString pathTemplate = m_exportTemplate;
    BookFiles::ExportOptions options;
    options.format = format;
    options.writeMetadata = m_settings.writeMetadataOnExport();
    options.converterCommand = m_settings.converterCommand();

    QProgressDialog progress(Strings::text(QStringLiteral("message.export_progress"), language).arg(0).arg(ids.size()),
                             Strings::text(QStringLiteral("settings.cancel"), language), 0, int(ids.size()), this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(300);

    // Export runs on its own thread + DB connection; the GUI stays responsive.
    QThread *thread = QThread::create([shared, ids, dbPaths, pathTemplate, options, exportFolder]() {
        QHash<int, QVector<int>> idsBySlot;
        for (int id : ids) {
            idsBySlot[BookTableModel::slotOf(id)] << id;
        }
        for (auto slot = idsBySlot.cbegin(); slot != idsBySlot.cend() && !shared->cancel; ++slot) {
            BookDatabase database;
            QString error;
            if (!database.open(dbPaths.value(slot.key()), &error)) {
                shared->failures << error;
                shared->processed += int(slot.value().size());
                continue;
            }
            const QVector<int> &globalIds = slot.value();
            for (qsizetype start = 0; start < globalIds.size() && !shared->cancel; start += 200) {
                const QVector<int> chunk = globalIds.mid(start, 200);
                QVector<int> local;
                for (int id : chunk) {
                    local << BookTableModel::localId(id);
                }
                const QHash<int, BookRecord> records = database.loadBooksByIds(local, &error);
                for (int id : chunk) {
                    if (shared->cancel) {
                        break;
                    }
                    const auto it = records.constFind(BookTableModel::localId(id));
                    if (it != records.constEnd()) {
                        // A multi-format book: the file that fits the target format best.
                        const BookRecord source = it->formats.isEmpty()
                            ? *it
                            : BookFiles::exportSource(database.formatSiblings(it->id), options.format);
                        const QString relative = exportRelativePath(pathTemplate, *it);
                        QString exportError;
                        if (relative.isEmpty()) {
                            shared->failures << QStringLiteral("No export filename for record: %1").arg(it->title);
                        } else if (BookFiles::exportBook(source, QDir(exportFolder).filePath(relative), options,
                                                         &exportError)) {
                            shared->exportedIds.insert(id);
                        } else {
                            shared->failures << exportError;
                        }
                    }
                    ++shared->processed;
                }
            }
        }
    });

    QEventLoop loop;
    QTimer poll;
    poll.setInterval(150);
    connect(&poll, &QTimer::timeout, &progress, [&]() {
        progress.setValue(shared->processed.load());
        progress.setLabelText(Strings::text(QStringLiteral("message.export_progress"), language)
                                  .arg(shared->processed.load())
                                  .arg(ids.size()));
    });
    connect(&progress, &QProgressDialog::canceled, &progress, [shared]() { shared->cancel = true; });
    connect(thread, &QThread::finished, &loop, &QEventLoop::quit);
    poll.start();
    thread->start();
    loop.exec();
    thread->wait();
    delete thread;
    poll.stop();
    progress.reset();

    m_model->uncheckIds(shared->exportedIds);
    if (!shared->failures.isEmpty()) {
        QMessageBox::warning(this, Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.export_failed"), language)
                                 .arg(shared->failures.mid(0, 50).join(QStringLiteral("\n"))));
    }
    updateStatus(Strings::text(QStringLiteral("message.export_done"), language).arg(shared->exportedIds.size()));
}

void MainWindow::openSettings()
{
    openSettingsAt(SettingsDialog::GeneralTab);
}

bool MainWindow::openSettingsAt(int tab)
{
    SettingsDialog dialog(m_settings, this);
    dialog.setLanguageContext(m_settings.language());
    dialog.setCurrentTab(SettingsDialog::Tab(tab));
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }

    QString errorMessage;
    m_settings.setExportFolder(dialog.exportFolder());
    m_settings.setExportPathTemplate(dialog.exportPathTemplate());
    m_settings.setExportFormat(dialog.exportFormat());
    m_settings.setWriteMetadataOnExport(dialog.writeMetadata());
    m_settings.setConverterCommand(dialog.converterCommand());
    for (const char *format : {"fb2", "epub", "pdf", "djvu", "mobi", "azw3", "docx", "doc", "rtf", "chm"}) {
        m_settings.setReaderCommand(QLatin1String(format), dialog.readerCommand(QLatin1String(format)));
    }
    dialog.saveEmailSettings(m_settings);
    m_settings.setTheme(dialog.theme());
    m_settings.setLanguage(dialog.language());
    m_exportTemplate = m_settings.exportPathTemplate();
    m_settings.applyTheme(*qApp);
    if (m_database.isOpen()) {
        m_database.setDatabaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate(), &errorMessage);
    }
    retranslateUi();
    return true;
}

// ---- filters / UI ----------------------------------------------------------------------------

void MainWindow::applyFilters()
{
    BookFilter filter;
    filter.title = m_titleFilterEdit->text().trimmed();
    filter.author = m_authorFilterEdit->text().trimmed();
    filter.series = m_seriesFilterEdit->text().trimmed();
    filter.language = m_languageFilterEdit->text().trimmed();
    filter.publicationYearFrom = yearFromText(m_pubYearFromEdit->text());
    filter.publicationYearTo = yearFromText(m_pubYearToEdit->text());
    filter.addedYearFrom = yearFromText(m_addedYearFromEdit->text());
    filter.addedYearTo = yearFromText(m_addedYearToEdit->text());
    filter.hideDuplicates = m_hideDuplicatesCheck->isChecked();
    fillLibraryFilter(filter);

    const int genreIndex = m_genreCombo->currentIndex();
    const QString genreText = m_genreCombo->currentText().trimmed();
    if (genreIndex > 0 && genreText == m_genreCombo->itemText(genreIndex).trimmed()) {
        const QStringList categoryCodes = m_genreCombo->itemData(genreIndex, Qt::UserRole + 1).toStringList();
        filter.genreCodes = categoryCodes.isEmpty() ? QStringList{m_genreCombo->itemData(genreIndex).toString()}
                                                    : categoryCodes;
    } else if (!genreText.isEmpty() && genreText != m_genreCombo->itemText(0)) {
        filter.genre = genreText;
        filter.genreTextCodes = GenreCatalog::codesMatching(genreText);
    }
    m_model->setFilter(filter);
    updateBooksInViewStatus();
}

void MainWindow::buildUi()
{
    auto *centralWidget = new QWidget(this);
    auto *rootLayout = new QVBoxLayout(centralWidget);

    auto *buttonLayout = new QHBoxLayout;
    m_exportButton = new QPushButton(centralWidget);
    m_toolsButton = new QPushButton(centralWidget);
    m_settingsButton = new QPushButton(centralWidget);
    auto *toolsMenu = new QMenu(m_toolsButton);
    m_importInpxAction = toolsMenu->addAction(QString(), this, &MainWindow::importFromInpx);
    m_verifyInpxAction = toolsMenu->addAction(QString(), this, &MainWindow::verifyAgainstInpx);
    toolsMenu->addSeparator();
    m_compactAction = toolsMenu->addAction(QString(), this, &MainWindow::compactDatabase);
    m_toolsButton->setMenu(toolsMenu);
    m_toolsMenu = toolsMenu;

    for (QPushButton *button : {m_exportButton, m_toolsButton, m_settingsButton}) {
        buttonLayout->addWidget(button);
    }
    buttonLayout->addStretch();

    m_titleFilterEdit = new QLineEdit(centralWidget);
    m_authorFilterEdit = new QLineEdit(centralWidget);
    m_seriesFilterEdit = new QLineEdit(centralWidget);
    m_genreCombo = new QComboBox(centralWidget);
    m_genreCombo->setEditable(true);
    m_genreCombo->setInsertPolicy(QComboBox::NoInsert);
    m_genreCombo->setMinimumContentsLength(18);
    m_genreCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_genreCombo->setCompleter(new GenreCompleter(m_genreCombo->model(), m_genreCombo));
    m_genreCombo->completer()->setCompletionMode(QCompleter::PopupCompletion);
    m_genreCombo->completer()->setFilterMode(Qt::MatchContains);
    // Match the hidden search text (code + names in every language + category words), not only
    // the visible label: in English the detective genres are called "Mystery …".
    m_genreCombo->completer()->setCompletionRole(kGenreSearchRole);
    m_genreCombo->completer()->setCaseSensitivity(Qt::CaseInsensitive);
    // The languages of the library to pick from, or any text (matched as part of the language).
    m_languageCombo = new QComboBox(centralWidget);
    m_languageCombo->setEditable(true);
    m_languageCombo->setInsertPolicy(QComboBox::NoInsert);
    m_languageCombo->setCompleter(nullptr);  // the items are labels, not filter text
    m_languageCombo->setMinimumContentsLength(8);
    m_languageCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_languageFilterEdit = m_languageCombo->lineEdit();
    m_pubYearFromEdit = new QLineEdit(centralWidget);
    m_pubYearToEdit = new QLineEdit(centralWidget);
    m_addedYearFromEdit = new QLineEdit(centralWidget);
    m_addedYearToEdit = new QLineEdit(centralWidget);
    m_hideDuplicatesCheck = new QCheckBox(centralWidget);

    const QList<QLineEdit *> textFilters{m_titleFilterEdit, m_authorFilterEdit, m_seriesFilterEdit, m_languageFilterEdit};
    const QList<QLineEdit *> yearFilters{m_pubYearFromEdit, m_pubYearToEdit, m_addedYearFromEdit, m_addedYearToEdit};

    auto *filtersLayout = new QHBoxLayout;
    filtersLayout->addWidget(m_titleFilterEdit, 3);
    filtersLayout->addWidget(m_authorFilterEdit, 3);
    filtersLayout->addWidget(m_seriesFilterEdit, 2);
    filtersLayout->addWidget(m_genreCombo, 3);
    filtersLayout->addWidget(m_languageCombo, 1);
    auto *yearsLayout = new QHBoxLayout;
    for (QLineEdit *edit : yearFilters) {
        yearsLayout->addWidget(edit);
    }
    yearsLayout->addWidget(m_hideDuplicatesCheck);
    yearsLayout->addStretch();
    for (QLineEdit *edit : textFilters + yearFilters) {
        edit->setClearButtonEnabled(true);
    }

    m_model = new BookTableModel(this);
    // A group filter means "the group with this name" in the other shown collections.
    // Per collection: group ids by name, "also in other collections", full-text matches.
    m_model->setFilterAdjuster([this](int slot, const BookFilter &filter) { return adjustFilterForSlot(slot, filter); });
    m_model->setAlsoInProvider([this](const BookRecord &book) { return alsoInText(book); });
    m_model->setGenreFormatter([this](const QString &codes) {
        return GenreCatalog::displayList(codes, m_settings.language());
    });

    m_tableView = new QTableView(centralWidget);
    m_tableView->setModel(m_model);
    m_tableView->setAlternatingRowColors(true);
    m_tableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tableView->setWordWrap(false);
    m_tableView->horizontalHeader()->setStretchLastSection(true);
    m_tableView->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_tableView->horizontalHeader()->setSortIndicatorShown(true);
    m_tableView->horizontalHeader()->setSortIndicator(BookDatabase::AuthorColumn, Qt::AscendingOrder);
    m_tableView->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tableView->horizontalHeader(), &QHeaderView::customContextMenuRequested, this, &MainWindow::showHeaderMenu);
    m_insightsWatcher = new QFutureWatcher<std::shared_ptr<const CollectionInsights>>(this);
    connect(m_insightsWatcher, &QFutureWatcherBase::finished, this, &MainWindow::onInsightsReady);
    // The background job opens databases of its own: stop it before Qt's SQL drivers go away on quit.
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        if (m_insightsWatcher->isRunning()) {
            if (m_insightsCancel) {
                m_insightsCancel->store(true);
            }
            m_insightsWatcher->waitForFinished();
        }
    });
    m_insightsTimer = new QTimer(this);
    m_insightsTimer->setSingleShot(true);
    m_insightsTimer->setInterval(1500);
    connect(m_insightsTimer, &QTimer::timeout, this, &MainWindow::rebuildInsights);
    // Fixed row height: the view never has to measure rows it does not show.
    m_tableView->verticalHeader()->setVisible(false);
    m_tableView->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_tableView->verticalHeader()->setDefaultSectionSize(QFontMetrics(font()).height() + 8);
    const int wideColumn = QFontMetrics(font()).horizontalAdvance(QStringLiteral("W")) * 40 + 18;
    m_tableView->setColumnWidth(BookDatabase::SelectColumn, QFontMetrics(font()).horizontalAdvance(QStringLiteral("WWWWW")));
    m_tableView->setColumnWidth(BookDatabase::TitleColumn, wideColumn);
    m_tableView->setColumnWidth(BookDatabase::AuthorColumn, wideColumn);
    m_tableView->setColumnWidth(BookDatabase::GenreColumn, wideColumn / 2);

    m_statusLabel = new QLabel(centralWidget);
    m_messageLabel = new QLabel(centralWidget);
    auto *statusLayout = new QHBoxLayout;
    statusLayout->addWidget(m_statusLabel);
    statusLayout->addStretch();
    statusLayout->addWidget(m_messageLabel);

    // Filters hit SQLite, so wait until typing pauses.
    m_filterTimer = new QTimer(this);
    m_filterTimer->setSingleShot(true);
    m_filterTimer->setInterval(250);
    connect(m_filterTimer, &QTimer::timeout, this, &MainWindow::applyFilters);

    rootLayout->addLayout(buttonLayout);
    rootLayout->addLayout(filtersLayout);
    rootLayout->addLayout(yearsLayout);
    buildLibraryUi(centralWidget, rootLayout, buttonLayout, yearsLayout);  // + table/details splitter
    rootLayout->addLayout(statusLayout);

    setCentralWidget(centralWidget);
    resize(1440, 820);

    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::exportSelectedBooks);
    connect(m_settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    for (QLineEdit *edit : textFilters + yearFilters) {
        connect(edit, &QLineEdit::textChanged, m_filterTimer, qOverload<>(&QTimer::start));
        connect(edit, &QLineEdit::returnPressed, this, [this]() {
            m_filterTimer->stop();
            applyFilters();
        });
    }
    connect(m_genreCombo, &QComboBox::editTextChanged, m_filterTimer, qOverload<>(&QTimer::start));
    connect(m_genreCombo, &QComboBox::activated, this, [this]() {
        m_filterTimer->stop();
        applyFilters();
    });
    connect(m_languageCombo, &QComboBox::activated, this, [this](int index) {
        // The item shows "ru — русский (400 328)"; the filter is its code.
        m_languageCombo->setEditText(m_languageCombo->itemData(index).toString());
        m_filterTimer->stop();
        applyFilters();
    });
    connect(m_hideDuplicatesCheck, &QCheckBox::toggled, this, &MainWindow::applyFilters);
    connect(m_model, &BookTableModel::checkedCountChanged, this, [this]() { updateBooksInViewStatus(); });
    connect(m_model, &BookTableModel::queryStarted, this, [this]() {
        m_queryRunning = true;
        updateBooksInViewStatus();
    });
    connect(m_model, &BookTableModel::queryFinished, this, [this](int, qint64 elapsedMs) {
        m_queryRunning = m_model->isQueryRunning();
        m_lastQueryMs = elapsedMs;
        if (!m_model->lastError().isEmpty()) {
            updateStatus(m_model->lastError());
        }
        updateBooksInViewStatus();
    });

    auto *toggleSelectionShortcut = new QShortcut(QKeySequence(Qt::Key_Space), m_tableView);
    toggleSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(toggleSelectionShortcut, &QShortcut::activated, this, &MainWindow::toggleSelectedRowsForExport);
    // Double click opens the book (Space and the check box column mark rows for export).
    connect(m_tableView, &QTableView::doubleClicked, this, &MainWindow::openBookByIndex);
}

QString MainWindow::stageText(const QString &stage, int processed, int total) const
{
    const QString label = Strings::text(QStringLiteral("stage.") + stage, m_settings.language());
    return total > 0 ? QStringLiteral("%1: %2 / %3").arg(label).arg(processed).arg(total) : label + QStringLiteral("…");
}

void MainWindow::retranslateUi()
{
    const AppLanguage language = m_settings.language();

    setWindowTitle(Strings::text(QStringLiteral("app.title"), language));
    m_exportButton->setText(Strings::text(QStringLiteral("button.export"), language));
    m_toolsButton->setText(Strings::text(QStringLiteral("button.tools"), language));
    m_settingsButton->setText(Strings::text(QStringLiteral("button.settings"), language));
    m_importInpxAction->setText(Strings::text(QStringLiteral("tools.import_inpx"), language));
    m_verifyInpxAction->setText(Strings::text(QStringLiteral("tools.verify_inpx"), language));
    m_compactAction->setText(Strings::text(QStringLiteral("tools.compact"), language));

    m_titleFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.title"), language));
    m_authorFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.author"), language));
    m_seriesFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.series"), language));
    m_genreCombo->lineEdit()->setPlaceholderText(Strings::text(QStringLiteral("filter.genre"), language));
    m_languageFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.language"), language));
    m_pubYearFromEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_pub_from"), language));
    m_pubYearToEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_pub_to"), language));
    m_addedYearFromEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_added_from"), language));
    m_addedYearToEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_added_to"), language));
    // Year boxes are as wide as their (translated) placeholder, so it is never cut off.
    for (QLineEdit *edit : {m_pubYearFromEdit, m_pubYearToEdit, m_addedYearFromEdit, m_addedYearToEdit}) {
        edit->setFixedWidth(edit->fontMetrics().horizontalAdvance(edit->placeholderText()) + 36);
    }
    m_hideDuplicatesCheck->setText(Strings::text(QStringLiteral("filter.hide_duplicates"), language));
    m_hideDuplicatesCheck->setToolTip(Strings::text(QStringLiteral("filter.hide_duplicates_tooltip"), language));

    m_model->setHeaderLabels({
        Strings::text(QStringLiteral("table.select"), language),
        Strings::text(QStringLiteral("table.title"), language),
        Strings::text(QStringLiteral("table.author"), language),
        Strings::text(QStringLiteral("table.genre"), language),
        Strings::text(QStringLiteral("table.year_publication"), language),
        Strings::text(QStringLiteral("table.year_added"), language),
        Strings::text(QStringLiteral("table.language"), language),
        Strings::text(QStringLiteral("table.rating"), language),
        Strings::text(QStringLiteral("table.read"), language),
        Strings::text(QStringLiteral("table.location"), language),
        Strings::text(QStringLiteral("table.format"), language),
        Strings::text(QStringLiteral("table.collection"), language),
        Strings::text(QStringLiteral("table.opened"), language),
        Strings::text(QStringLiteral("table.also_in"), language),
    });
    retranslateLibraryUi();
    // Genre names are language dependent.
    m_model->setGenreFormatter([this](const QString &codes) {
        return GenreCatalog::displayList(codes, m_settings.language());
    });
    if (m_database.isOpen()) {
        populateGenreCombo();
        populateLanguageCombo();
    }
    updateBooksInViewStatus();
}

void MainWindow::updateStatus(const QString &message)
{
    m_messageLabel->setText(message);
}

void MainWindow::updateBooksInViewStatus()
{
    const AppLanguage language = m_settings.language();
    QStringList parts;
    if (m_database.isOpen() && m_model && m_model->sourceCount() > 1) {
        QStringList names;
        for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
            names << m_model->sourceName(slot);
        }
        parts << Strings::text(QStringLiteral("status.collections"), language).arg(names.join(QStringLiteral(", ")));
    } else if (m_database.isOpen()) {
        parts << Strings::text(QStringLiteral("message.open_db"), language).arg(m_database.databasePath());
    } else {
        parts << Strings::text(QStringLiteral("status.ready"), language);
    }
    if (m_queryRunning) {
        parts << Strings::text(QStringLiteral("status.searching"), language);
    } else {
        parts << Strings::text(QStringLiteral("status.books_in_view"), language).arg(m_model ? m_model->rowCount() : 0);
    }
    if (m_model && m_model->checkedCount() > 0) {
        parts << Strings::text(QStringLiteral("status.selected"), language).arg(m_model->checkedCount());
    }
    m_statusLabel->setText(parts.join(QStringLiteral(" · ")));
    m_statusLabel->setToolTip(m_lastQueryMs >= 0 ? QStringLiteral("%1 ms").arg(m_lastQueryMs) : QString());
}

void MainWindow::toggleSelectedRowsForExport()
{
    const auto *selectionModel = m_tableView->selectionModel();
    if (!selectionModel) {
        return;
    }
    QList<int> rows;
    for (const QModelIndex &index : selectionModel->selectedRows()) {
        rows << index.row();
    }
    if (!rows.isEmpty()) {
        m_model->toggleRows(rows);
    }
}

void MainWindow::openBookByIndex(const QModelIndex &index)
{
    if (!index.isValid() || index.column() == BookDatabase::SelectColumn) {
        return;
    }
    const BookRecord book = m_model->bookAt(index.row());
    if (book.id > 0) {
        openBook(book);
    }
}

// ---- UI state ---------------------------------------------------------------------------------

void MainWindow::saveUiState()
{
    m_settings.setUiValue(QStringLiteral("geometry"), saveGeometry());
    // v5 added the Format and Collection columns: older saved states have fewer sections.
    m_settings.setUiValue(QStringLiteral("header6"), m_tableView->horizontalHeader()->saveState());
    m_settings.setUiValue(QStringLiteral("filter/title"), m_titleFilterEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/author"), m_authorFilterEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/series"), m_seriesFilterEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/genre"), m_genreCombo->currentText());
    m_settings.setUiValue(QStringLiteral("filter/genreCode"), m_genreCombo->currentData().toString());
    m_settings.setUiValue(QStringLiteral("filter/language"), m_languageFilterEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/pubFrom"), m_pubYearFromEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/pubTo"), m_pubYearToEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/addedFrom"), m_addedYearFromEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/addedTo"), m_addedYearToEdit->text());
    m_settings.setUiValue(QStringLiteral("filter/hideDuplicates"), m_hideDuplicatesCheck->isChecked());
    m_settings.setUiValue(QStringLiteral("splitter"), m_splitter->saveState());
    m_settings.setUiValue(QStringLiteral("moreFilters"), m_moreFiltersButton->isChecked());
    BookFilter extra;
    fillLibraryFilter(extra);
    extra.addedSince.clear();  // relative ("last N days") → saved as the combo index
    m_settings.setUiValue(QStringLiteral("filter/extra"), extra.toVariantMap());
    m_settings.setUiValue(QStringLiteral("filter/addedSinceIndex"), m_addedSinceCombo->currentIndex());
}

void MainWindow::restoreUiState()
{
    restoreGeometry(m_settings.uiValue(QStringLiteral("geometry")).toByteArray());
    const QByteArray header = m_settings.uiValue(QStringLiteral("header6")).toByteArray();
    if (!header.isEmpty()) {
        m_tableView->horizontalHeader()->restoreState(header);
    }
    // Columns hidden from the header menu (default: the reading-history column).
    m_userHiddenColumns.clear();
    const QVariant hidden = m_settings.uiValue(QStringLiteral("hiddenColumns"));
    if (hidden.isValid()) {
        for (const QVariant &value : hidden.toList()) {
            m_userHiddenColumns.insert(value.toInt());
        }
    } else {
        m_userHiddenColumns.insert(BookDatabase::OpenedColumn);
    }
    applyColumnVisibility();
    // Sorting follows the restored header indicator.
    m_tableView->setSortingEnabled(true);

    m_titleFilterEdit->setText(m_settings.uiValue(QStringLiteral("filter/title")).toString());
    m_authorFilterEdit->setText(m_settings.uiValue(QStringLiteral("filter/author")).toString());
    m_seriesFilterEdit->setText(m_settings.uiValue(QStringLiteral("filter/series")).toString());
    m_languageFilterEdit->setText(m_settings.uiValue(QStringLiteral("filter/language")).toString());
    m_pubYearFromEdit->setText(m_settings.uiValue(QStringLiteral("filter/pubFrom")).toString());
    m_pubYearToEdit->setText(m_settings.uiValue(QStringLiteral("filter/pubTo")).toString());
    m_addedYearFromEdit->setText(m_settings.uiValue(QStringLiteral("filter/addedFrom")).toString());
    m_addedYearToEdit->setText(m_settings.uiValue(QStringLiteral("filter/addedTo")).toString());
    m_hideDuplicatesCheck->setChecked(m_settings.uiValue(QStringLiteral("filter/hideDuplicates"), false).toBool());
    const QByteArray splitter = m_settings.uiValue(QStringLiteral("splitter")).toByteArray();
    if (!splitter.isEmpty()) {
        m_splitter->restoreState(splitter);
    } else {
        m_splitter->setSizes({1100, 340});
    }
    {
        const BookFilter extra = BookFilter::fromVariantMap(m_settings.uiValue(QStringLiteral("filter/extra")).toMap());
        m_anyTextEdit->setText(extra.anyText);
        m_annotationEdit->setText(extra.annotation);
        m_keywordsEdit->setText(extra.keywords);
        const auto select = [](QComboBox *combo, const QVariant &value) {
            combo->setCurrentIndex(qMax(0, combo->findData(value)));
        };
        select(m_formatCombo, extra.format);
        select(m_libRateCombo, extra.libRateMin);
        select(m_myRatingCombo, extra.userRatingMin);
        select(m_readCombo, extra.readState);
        select(m_alsoInCombo, extra.alsoInState);
        m_fullTextEdit->setText(extra.fullText);
        m_addedSinceCombo->setCurrentIndex(
            qBound(0, m_settings.uiValue(QStringLiteral("filter/addedSinceIndex"), 0).toInt(), m_addedSinceCombo->count() - 1));
        // The group combo is filled once the database is open; remember the id meanwhile.
        if (extra.groupId > 0) {
            m_groupCombo->addItem(QString::number(extra.groupId), extra.groupId);
            m_groupCombo->setCurrentIndex(m_groupCombo->count() - 1);
        }
        m_moreFiltersButton->setChecked(m_settings.uiValue(QStringLiteral("moreFilters"), false).toBool());
    }
    const QString genreCode = m_settings.uiValue(QStringLiteral("filter/genreCode")).toString();
    const QString genreText = m_settings.uiValue(QStringLiteral("filter/genre")).toString();
    if (!genreCode.isEmpty()) {
        // Real item appears once the DB is open; keep the code so populateGenreCombo can select it.
        m_genreCombo->addItem(genreText, genreCode);
        m_genreCombo->setCurrentIndex(m_genreCombo->count() - 1);
    } else {
        m_genreCombo->setEditText(genreText);
    }
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    if (m_startupLoadTriggered) {
        return;
    }
    m_startupLoadTriggered = true;
    QTimer::singleShot(0, this, &MainWindow::loadSavedDatabase);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveUiState();
    QMainWindow::closeEvent(event);
}
