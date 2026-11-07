#include "main_window.h"

#include "archive_scanner.h"
#include "book_table_model.h"
#include "create_db_dialog.h"
#include "database_load_worker.h"
#include "scan_distribution.h"
#include "scan_worker.h"
#include "settings_dialog.h"
#include "text_catalog.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDate>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QShortcut>
#include <QShowEvent>
#include <QThread>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <functional>

namespace {

QString normalizePath(const QString &value)
{
    QString result = value;
    result.replace(QChar('/'), QChar('_'));
    result.replace(QChar('\\'), QChar('_'));
    return result;
}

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

// Scan progress window: Esc / the window close button request a cancel instead of
// closing the dialog while worker threads are still running.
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

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    buildUi();
    m_exportTemplate = m_settings.exportPathTemplate();
    m_settings.applyTheme(*qApp);
    retranslateUi();
}

void MainWindow::createDatabase()
{
    const QString initialDbFolder = m_database.databasePath().isEmpty()
                                       ? QDir::homePath()
                                       : QFileInfo(m_database.databasePath()).absolutePath();
    const QString initialArchiveFolder = m_lastLibraryDirectory.isEmpty()
                                            ? QDir::homePath()
                                            : m_lastLibraryDirectory;

    CreateDbDialog dialog(m_settings, initialDbFolder, initialArchiveFolder, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString databaseFolder = dialog.databaseFolder();
    const QString archiveFolderInput = dialog.archiveFolder();
    const QString dbFileName = dialog.databaseFileName();
    const bool fullRebuild = dialog.fullRebuild();
    const int requestedThreads = dialog.threadCount();
    const AppLanguage language = m_settings.language();

    if (databaseFolder.isEmpty() || archiveFolderInput.isEmpty() || !QDir(archiveFolderInput).exists()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.invalid_create_db"), language));
        return;
    }
    const QString archiveFolder = ArchiveScanner::canonicalDirectory(archiveFolderInput);
    const QString dbPath = QDir(databaseFolder).filePath(dbFileName);

    if (!QDir(databaseFolder).exists() && !QDir().mkpath(databaseFolder)) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.db_open_failed"), language)
                                 .arg(QStringLiteral("Cannot create database folder.")));
        return;
    }

    m_model->setDatabase(nullptr);
    QString errorMessage;
    if (!m_database.open(dbPath, &errorMessage)) {
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), language),
                              Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
        return;
    }

    m_lastLibraryDirectory = archiveFolder;
    const bool hasHistory = !m_database.archivePathOptions().isEmpty() || m_database.totalBookCount() > 0;
    if (!fullRebuild && hasHistory) {
        runIncrementalUpdate(dbPath, archiveFolder, requestedThreads);
        return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    const QStringList files = ScanDistribution::normalizeAndUniqueFiles(ArchiveScanner::listScannableFiles(archiveFolder));
    QApplication::restoreOverrideCursor();
    if (files.isEmpty()) {
        m_model->setDatabase(&m_database);
        updateStatus(Strings::text(QStringLiteral("message.scan_failed"), language));
        return;
    }

    ScanJob job;
    job.databasePath = dbPath;
    job.libraryPath = archiveFolder;
    job.files = files;
    job.threadCount = requestedThreads;
    job.fullRebuild = true;
    runScan(job);
}

void MainWindow::updateDatabase()
{
    const AppLanguage language = m_settings.language();
    if (!m_database.isOpen()) {
        QMessageBox::information(this,
                                 Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.no_open_db"), language));
        return;
    }

    const QString libraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
    if (libraryPath.isEmpty() || !QDir(libraryPath).exists()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.library_missing"), language).arg(libraryPath));
        return;
    }

    runIncrementalUpdate(m_database.databasePath(), libraryPath, qMax(1, QThread::idealThreadCount()));
}

void MainWindow::runIncrementalUpdate(const QString &databasePath, const QString &libraryPath, int threadCount)
{
    const AppLanguage language = m_settings.language();
    const QString canonicalLibrary = ArchiveScanner::canonicalDirectory(libraryPath);

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QList<ScannedArchiveRecord> backfill;
    const QHash<QString, KnownFileState> known = m_database.knownFiles(canonicalLibrary);
    const IncrementalScanPlan plan = ArchiveScanner::planIncrementalScan(canonicalLibrary, known, &backfill);
    QString errorMessage;
    m_database.backfillFileMetadata(backfill, &errorMessage);
    QApplication::restoreOverrideCursor();

    if (plan.newFiles.isEmpty() && plan.changedFiles.isEmpty() && plan.retryFiles.isEmpty()
        && plan.missingFiles.isEmpty()) {
        m_model->setDatabase(&m_database);
        updateBooksInViewStatus();
        QMessageBox::information(this,
                                 Strings::text(QStringLiteral("app.title"), language),
                                 Strings::text(QStringLiteral("message.update_nothing"), language));
        return;
    }

    // Summary dialog: what was found, and the two opt-in actions.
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
    layout->addWidget(retryCheck);

    auto *removeCheck = new QCheckBox(Strings::text(QStringLiteral("update.remove_missing"), language), &summary);
    removeCheck->setEnabled(!plan.missingFiles.isEmpty());
    layout->addWidget(removeCheck);
    if (!plan.missingFiles.isEmpty()) {
        const int knownCount = int(known.size());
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
        m_model->setDatabase(&m_database);
        updateBooksInViewStatus();
        return;
    }

    ScanJob job;
    job.databasePath = databasePath;
    job.libraryPath = canonicalLibrary;
    job.files = plan.newFiles + plan.changedFiles;
    if (retryCheck->isChecked()) {
        job.files << plan.retryFiles;
    }
    job.files = ScanDistribution::normalizeAndUniqueFiles(job.files);
    if (removeCheck->isChecked()) {
        job.removedRelativePaths = plan.missingFiles;
    }
    job.threadCount = threadCount;
    job.fullRebuild = false;

    if (job.files.isEmpty() && job.removedRelativePaths.isEmpty()) {
        m_model->setDatabase(&m_database);
        updateStatus(Strings::text(QStringLiteral("message.no_changes"), language));
        return;
    }
    runScan(job);
}

void MainWindow::runScan(const ScanJob &job)
{
    const AppLanguage language = m_settings.language();
    m_model->setDatabase(nullptr);

    const int fileCount = int(job.files.size());
    const int threadCount = fileCount > 0 ? qBound(1, job.threadCount, fileCount) : 0;
    const QVector<QStringList> filesByThread = threadCount > 0
        ? ScanDistribution::splitFilesByThread(job.files, threadCount)
        : QVector<QStringList>{};

    auto *dialogWindow = new ScanProgressDialog(this);
    dialogWindow->setWindowTitle(Strings::text(QString::fromLatin1(job.fullRebuild ? "dialog.scan_progress" : "dialog.update_db"), language));
    dialogWindow->setWindowModality(Qt::ApplicationModal);
    dialogWindow->setMinimumWidth(640);

    auto *layout = new QVBoxLayout(dialogWindow);
    auto *statusLabel = new QLabel(Strings::text(QStringLiteral("message.scan_running"), language), dialogWindow);
    auto *progressBar = new QProgressBar(dialogWindow);
    progressBar->setRange(0, fileCount + 1);
    progressBar->setValue(0);
    auto *threadStatusLabel = new QLabel(dialogWindow);
    threadStatusLabel->setWordWrap(true);

    auto *buttonBox = new QDialogButtonBox(dialogWindow);
    QPushButton *stopButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.stop"), language),
                                                  QDialogButtonBox::ActionRole);
    QPushButton *cancelButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.cancel"), language),
                                                    QDialogButtonBox::RejectRole);

    layout->addWidget(statusLabel);
    layout->addWidget(progressBar);
    layout->addWidget(threadStatusLabel);
    layout->addWidget(buttonBox);

    QVector<int> processedByThread(threadCount, 0);
    QVector<int> totalByThread(threadCount, 0);
    QVector<QString> currentByThread(threadCount, QStringLiteral("—"));
    QList<ScanResult> partialResults(threadCount);
    QVector<ScanWorker *> workers(threadCount, nullptr);
    bool cancelRequested = false;
    bool stopRequested = false;
    int completedWorkers = 0;
    QString currentFileForStatus;

    auto updateProgress = [&]() {
        int globalProcessed = 0;
        QStringList threadLines;
        for (int index = 0; index < threadCount; ++index) {
            globalProcessed += processedByThread[index];
            threadLines << Strings::text(QStringLiteral("message.thread_progress"), language)
                               .arg(index + 1)
                               .arg(processedByThread[index])
                               .arg(totalByThread[index])
                               .arg(currentByThread[index]);
        }
        globalProcessed = qMin(globalProcessed, fileCount);
        progressBar->setValue(globalProcessed);
        threadStatusLabel->setText(threadLines.join(QChar::LineFeed));
        statusLabel->setText(Strings::text(QStringLiteral("message.scan_progress"), language)
                                 .arg(globalProcessed)
                                 .arg(fileCount)
                                 .arg(currentFileForStatus));
    };

    auto finishDialog = [dialogWindow]() {
        dialogWindow->allowClose = true;
        dialogWindow->accept();
    };

    auto finalizeDatabase = [&, this]() {
        if (cancelRequested) {
            m_model->setDatabase(&m_database);
            updateStatus(Strings::text(QStringLiteral("message.scan_canceled"), language));
            finishDialog();
            return;
        }

        stopButton->setEnabled(false);
        cancelButton->setEnabled(false);
        statusLabel->setText(Strings::text(QStringLiteral("message.saving_results"), language));
        progressBar->setValue(fileCount);
        QApplication::processEvents();

        QList<BookRecord> books;
        QList<ScannedArchiveRecord> scannedFiles;
        QStringList warnings;
        for (const ScanResult &result : partialResults) {
            books << result.books;
            scannedFiles << result.scannedArchives;
            warnings << result.warnings;
        }

        QString errorMessage;
        if (!m_database.applyScanResult(books, scannedFiles, job.fullRebuild, job.removedRelativePaths,
                                        job.libraryPath, &errorMessage)) {
            QMessageBox::critical(this,
                                  Strings::text(QStringLiteral("app.title"), language),
                                  Strings::text(QStringLiteral("message.db_open_failed"), language).arg(errorMessage));
            m_model->setDatabase(&m_database);
            finishDialog();
            return;
        }

        // Build browse indexes (and fill search columns of legacy rows) with progress.
        statusLabel->setText(Strings::text(QStringLiteral("message.index_build"), language));
        progressBar->setRange(0, 0);
        QApplication::processEvents();
        m_database.migrate(&errorMessage, [&](int processed, int total) {
            progressBar->setRange(0, qMax(1, total));
            progressBar->setValue(processed);
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        });

        m_settings.setSqlitePath(job.databasePath);
        if (job.fullRebuild || m_database.databaseSetting(QStringLiteral("collectionName")).isEmpty()) {
            m_settings.setCollectionName(QFileInfo(job.libraryPath).fileName());
            m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), &errorMessage);
        }
        m_exportTemplate = m_settings.exportPathTemplate();
        m_database.setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), job.libraryPath, &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("sqlitePath"), job.databasePath, &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("lastScan"), QDateTime::currentDateTime().toString(Qt::ISODate), &errorMessage);
        m_lastLibraryDirectory = job.libraryPath;
        m_model->setDatabase(&m_database);

        progressBar->setRange(0, fileCount + 1);
        progressBar->setValue(fileCount + 1);
        finishDialog();

        if (job.fullRebuild) {
            updateStatus(Strings::text(QStringLiteral("message.db_created"), language).arg(books.size()));
        } else {
            updateStatus(Strings::text(QStringLiteral("message.db_updated"), language)
                             .arg(books.size())
                             .arg(scannedFiles.size())
                             .arg(job.removedRelativePaths.size()));
        }

        if (!warnings.isEmpty()) {
            const int shown = 50;
            QString text = warnings.mid(0, shown).join(QStringLiteral("\n"));
            if (warnings.size() > shown) {
                text += QStringLiteral("\n… (+%1)").arg(warnings.size() - shown);
            }
            QMessageBox box(QMessageBox::Warning,
                            Strings::text(QStringLiteral("app.title"), language),
                            Strings::text(QStringLiteral("message.scan_warning"), language).arg(warnings.size()),
                            QMessageBox::Ok, this);
            box.setDetailedText(warnings.join(QStringLiteral("\n")));
            box.setInformativeText(text);
            box.exec();
        }

        if (job.fullRebuild && books.isEmpty()) {
            updateStatus(Strings::text(QStringLiteral("message.scan_failed"), language));
        }
    };

    auto onWorkerDone = [&]() {
        if (completedWorkers >= threadCount) {
            finalizeDatabase();
        }
    };

    for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex) {
        auto *thread = new QThread(this);
        auto *worker = new ScanWorker(threadIndex, job.libraryPath, filesByThread[threadIndex], nullptr);
        worker->moveToThread(thread);
        workers[threadIndex] = worker;

        connect(thread, &QThread::started, worker, &ScanWorker::start);
        connect(worker, &ScanWorker::progressUpdated, dialogWindow,
                [&](int threadId, int processed, int total, const QString &currentFile) {
                    processedByThread[threadId] = processed;
                    totalByThread[threadId] = total;
                    currentByThread[threadId] = QFileInfo(currentFile).fileName();
                    currentFileForStatus = currentByThread[threadId];
                    updateProgress();
                });
        connect(worker, &ScanWorker::finished, dialogWindow, [&, threadIndex, thread](const ScanResult &scanResult) {
            partialResults[threadIndex] = scanResult;
            ++completedWorkers;
            thread->quit();
            onWorkerDone();
        });
        connect(worker, &ScanWorker::stopped, dialogWindow, [&, threadIndex, thread](const ScanResult &scanResult) {
            partialResults[threadIndex] = scanResult;
            ++completedWorkers;
            thread->quit();
            onWorkerDone();
        });
        connect(worker, &ScanWorker::canceled, dialogWindow, [&, thread]() {
            ++completedWorkers;
            cancelRequested = true;
            thread->quit();
            onWorkerDone();
        });
        connect(thread, &QThread::finished, worker, &ScanWorker::deleteLater);
        connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    }

    connect(stopButton, &QPushButton::clicked, dialogWindow, [&]() {
        if (stopRequested) {
            return;
        }
        stopRequested = true;
        stopButton->setEnabled(false);
        for (ScanWorker *worker : workers) {
            worker->requestStop();
        }
    });

    auto requestCancel = [&]() {
        cancelRequested = true;
        stopButton->setEnabled(false);
        cancelButton->setEnabled(false);
        for (ScanWorker *worker : workers) {
            worker->requestCancel();
        }
    };
    connect(cancelButton, &QPushButton::clicked, dialogWindow, requestCancel);
    dialogWindow->onCloseRequested = requestCancel;

    if (threadCount == 0) {
        // Nothing to scan (only removals): finalize right away once the dialog runs.
        QTimer::singleShot(0, dialogWindow, finalizeDatabase);
    } else {
        for (ScanWorker *worker : workers) {
            worker->thread()->start();
        }
    }

    updateProgress();
    dialogWindow->exec();
    dialogWindow->deleteLater();
    updateBooksInViewStatus();
}

void MainWindow::openDatabase()
{
    const QString dbPath = QFileDialog::getOpenFileName(
        this,
        Strings::text(QStringLiteral("dialog.select_db"), m_settings.language()),
        m_settings.sqlitePath(),
        QStringLiteral("SQLite Database (*.sqlite *.db)"));

    if (dbPath.isEmpty()) {
        return;
    }
    startDatabaseLoad(dbPath);
}

void MainWindow::applyDatabaseSettings(const QString &dbPath)
{
    m_settings.setSqlitePath(dbPath);
    m_settings.setCollectionName(
        m_database.databaseSetting(QStringLiteral("collectionName"), QFileInfo(dbPath).completeBaseName()));

    const QString absoluteLibraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"));
    m_lastLibraryDirectory = absoluteLibraryPath.isEmpty() ? QFileInfo(dbPath).absolutePath() : absoluteLibraryPath;

    const QString storedTemplate = m_database.databaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate());
    m_settings.setExportPathTemplate(storedTemplate);
    m_exportTemplate = storedTemplate;
    if (m_settings.exportFolder().isEmpty()) {
        m_settings.setExportFolder(QDir(m_lastLibraryDirectory).filePath(QStringLiteral("export")));
    }
}

void MainWindow::exportSelectedBooks()
{
    const AppLanguage language = m_settings.language();
    const QString exportFolder = m_settings.exportFolder();
    if (exportFolder.isEmpty() || !QDir(exportFolder).exists()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), language),
                             Strings::text(QStringLiteral("message.no_export_folder"), language));
        return;
    }

    const QSet<int> checked = m_model->checkedIds();
    if (checked.isEmpty()) {
        updateStatus(Strings::text(QStringLiteral("message.nothing_selected"), language));
        return;
    }

    QVector<int> ids(checked.cbegin(), checked.cend());
    std::sort(ids.begin(), ids.end());

    QProgressDialog progress(Strings::text(QStringLiteral("button.export"), language),
                             Strings::text(QStringLiteral("settings.cancel"), language),
                             0, int(ids.size()), this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(500);

    int exportedCount = 0;
    QSet<int> exportedIds;
    QStringList failures;
    const int chunkSize = 200;
    for (int start = 0; start < ids.size() && !progress.wasCanceled(); start += chunkSize) {
        const QVector<int> chunk = ids.mid(start, chunkSize);
        QString errorMessage;
        const QHash<int, BookRecord> records = m_database.loadBooksByIds(chunk, &errorMessage);
        if (!errorMessage.isEmpty()) {
            failures << errorMessage;
            break;
        }

        for (int id : chunk) {
            progress.setValue(exportedCount + int(failures.size()));
            if (progress.wasCanceled()) {
                break;
            }
            const auto it = records.constFind(id);
            if (it == records.constEnd()) {
                continue;
            }
            const QString destinationPath = buildExportPath(*it);
            if (destinationPath.isEmpty()) {
                failures << QStringLiteral("No export filename for record: %1").arg(it->title);
                continue;
            }
            QString exportError;
            if (!ArchiveScanner::exportBook(*it, destinationPath, &exportError)) {
                failures << exportError;
                continue;
            }
            exportedIds.insert(id);
            ++exportedCount;
        }
    }
    progress.setValue(int(ids.size()));
    m_model->uncheckIds(exportedIds);

    if (!failures.isEmpty()) {
        QMessageBox::warning(
            this,
            Strings::text(QStringLiteral("app.title"), language),
            Strings::text(QStringLiteral("message.export_failed"), language).arg(failures.mid(0, 50).join(QStringLiteral("\n"))));
    }

    updateStatus(Strings::text(QStringLiteral("message.export_done"), language).arg(exportedCount));
}

void MainWindow::openSettings()
{
    QString errorMessage;
    SettingsDialog dialog(m_settings, this);
    dialog.setLanguageContext(m_settings.language());
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString previousDbPath = m_database.databasePath();
    m_settings.setCollectionName(dialog.collectionName());
    m_settings.setExportFolder(dialog.exportFolder());
    m_settings.setExportPathTemplate(dialog.exportPathTemplate());
    m_settings.setTheme(dialog.theme());
    m_settings.setLanguage(dialog.language());
    m_settings.setSqlitePath(dialog.sqlitePath());
    m_exportTemplate = m_settings.exportPathTemplate();
    m_settings.applyTheme(*qApp);
    if (m_database.isOpen() && previousDbPath == m_settings.sqlitePath()) {
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate(), &errorMessage);
    }
    retranslateUi();

    if (!m_settings.sqlitePath().isEmpty() && m_settings.sqlitePath() != previousDbPath
        && QFileInfo::exists(m_settings.sqlitePath())) {
        startDatabaseLoad(m_settings.sqlitePath());
    }
}

void MainWindow::applyFilters()
{
    BookFilter filter;
    filter.title = m_titleFilterEdit->text().trimmed();
    filter.author = m_authorFilterEdit->text().trimmed();
    filter.genre = m_genreFilterEdit->text().trimmed();
    filter.language = m_languageFilterEdit->text().trimmed();
    filter.publicationYearFrom = yearFromText(m_pubYearFromEdit->text());
    filter.publicationYearTo = yearFromText(m_pubYearToEdit->text());
    filter.addedYearFrom = yearFromText(m_addedYearFromEdit->text());
    filter.addedYearTo = yearFromText(m_addedYearToEdit->text());
    m_model->setFilter(filter);
    updateBooksInViewStatus();
}

void MainWindow::buildUi()
{
    auto *centralWidget = new QWidget(this);
    auto *rootLayout = new QVBoxLayout(centralWidget);

    auto *buttonLayout = new QHBoxLayout;
    m_createDbButton = new QPushButton(centralWidget);
    m_updateDbButton = new QPushButton(centralWidget);
    m_openDbButton = new QPushButton(centralWidget);
    m_exportButton = new QPushButton(centralWidget);
    m_settingsButton = new QPushButton(centralWidget);

    buttonLayout->addWidget(m_createDbButton);
    buttonLayout->addWidget(m_updateDbButton);
    buttonLayout->addWidget(m_openDbButton);
    buttonLayout->addWidget(m_exportButton);
    buttonLayout->addWidget(m_settingsButton);
    buttonLayout->addStretch();

    auto *filtersLayout = new QHBoxLayout;
    m_titleFilterEdit = new QLineEdit(centralWidget);
    m_authorFilterEdit = new QLineEdit(centralWidget);
    m_genreFilterEdit = new QLineEdit(centralWidget);
    m_languageFilterEdit = new QLineEdit(centralWidget);
    m_pubYearFromEdit = new QLineEdit(centralWidget);
    m_pubYearToEdit = new QLineEdit(centralWidget);
    m_addedYearFromEdit = new QLineEdit(centralWidget);
    m_addedYearToEdit = new QLineEdit(centralWidget);
    for (QLineEdit *edit : {m_titleFilterEdit, m_authorFilterEdit, m_genreFilterEdit, m_languageFilterEdit,
                            m_pubYearFromEdit, m_pubYearToEdit, m_addedYearFromEdit, m_addedYearToEdit}) {
        edit->setClearButtonEnabled(true);
        filtersLayout->addWidget(edit);
    }

    m_model = new BookTableModel(this);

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
    m_tableView->setSortingEnabled(true);
    // Fixed row height: the view never has to measure rows it does not show.
    m_tableView->verticalHeader()->setVisible(false);
    m_tableView->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_tableView->verticalHeader()->setDefaultSectionSize(QFontMetrics(font()).height() + 8);
    const int authorColumnSymbols = 40;
    const int authorWidth = QFontMetrics(font()).horizontalAdvance(QStringLiteral("W")) * authorColumnSymbols + 18;
    m_tableView->setColumnWidth(BookDatabase::SelectColumn, QFontMetrics(font()).horizontalAdvance(QStringLiteral("WWWWW")));
    m_tableView->setColumnWidth(BookDatabase::TitleColumn, authorWidth);
    m_tableView->setColumnWidth(BookDatabase::AuthorColumn, authorWidth);

    m_statusLabel = new QLabel(centralWidget);
    m_messageLabel = new QLabel(centralWidget);
    auto *statusLayout = new QHBoxLayout;
    statusLayout->addWidget(m_statusLabel);
    statusLayout->addStretch();
    statusLayout->addWidget(m_messageLabel);

    rootLayout->addLayout(buttonLayout);
    rootLayout->addLayout(filtersLayout);
    rootLayout->addWidget(m_tableView);
    rootLayout->addLayout(statusLayout);

    setCentralWidget(centralWidget);
    resize(1320, 760);

    // Filters hit SQLite, so wait until typing pauses.
    m_filterTimer = new QTimer(this);
    m_filterTimer->setSingleShot(true);
    m_filterTimer->setInterval(250);
    connect(m_filterTimer, &QTimer::timeout, this, &MainWindow::applyFilters);

    connect(m_createDbButton, &QPushButton::clicked, this, &MainWindow::createDatabase);
    connect(m_updateDbButton, &QPushButton::clicked, this, &MainWindow::updateDatabase);
    connect(m_openDbButton, &QPushButton::clicked, this, &MainWindow::openDatabase);
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::exportSelectedBooks);
    connect(m_settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    for (QLineEdit *edit : {m_titleFilterEdit, m_authorFilterEdit, m_genreFilterEdit, m_languageFilterEdit,
                            m_pubYearFromEdit, m_pubYearToEdit, m_addedYearFromEdit, m_addedYearToEdit}) {
        connect(edit, &QLineEdit::textChanged, m_filterTimer, qOverload<>(&QTimer::start));
        connect(edit, &QLineEdit::returnPressed, this, [this]() {
            m_filterTimer->stop();
            applyFilters();
        });
    }
    connect(m_model, &BookTableModel::checkedCountChanged, this, [this]() { updateBooksInViewStatus(); });

    auto *toggleSelectionShortcut = new QShortcut(QKeySequence(Qt::Key_Space), m_tableView);
    toggleSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(toggleSelectionShortcut, &QShortcut::activated, this, &MainWindow::toggleSelectedRowsForExport);

    connect(m_tableView, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        toggleRowExportByProxyIndex(index);
    });
}

void MainWindow::loadSavedDatabase()
{
    if (m_settings.sqlitePath().isEmpty() || !QFileInfo::exists(m_settings.sqlitePath())) {
        updateStatus(Strings::text(QStringLiteral("status.ready"), m_settings.language()));
        return;
    }
    startDatabaseLoad(m_settings.sqlitePath());
}

void MainWindow::startDatabaseLoad(const QString &databasePath)
{
    if (m_loadingProgressDialog) {
        return;  // a load is already running
    }

    m_model->setDatabase(nullptr);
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

    connect(worker,
            &DatabaseLoadWorker::progressUpdated,
            this,
            [this, databaseFileName](int processedRows, int totalRows) {
                if (!m_loadingProgressDialog) {
                    return;
                }
                if (totalRows > 0) {
                    m_loadingProgressDialog->setRange(0, totalRows);
                    m_loadingProgressDialog->setValue(qBound(0, processedRows, totalRows));
                    m_loadingProgressDialog->setLabelText(
                        Strings::text(QStringLiteral("message.migrating_database"), m_settings.language())
                            .arg(databaseFileName)
                            .arg(processedRows)
                            .arg(totalRows));
                }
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
        m_model->setDatabase(nullptr);
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        updateBooksInViewStatus();
        return;
    }

    applyDatabaseSettings(m_pendingDatabasePath);
    m_model->setDatabase(&m_database);
    if (!m_model->lastError().isEmpty()) {
        updateStatus(m_model->lastError());
    }
    updateBooksInViewStatus();
}

void MainWindow::retranslateUi()
{
    const AppLanguage language = m_settings.language();

    setWindowTitle(Strings::text(QStringLiteral("app.title"), language));
    m_createDbButton->setText(Strings::text(QStringLiteral("button.create_db"), language));
    m_updateDbButton->setText(Strings::text(QStringLiteral("button.update_db"), language));
    m_updateDbButton->setToolTip(Strings::text(QStringLiteral("button.update_db_tooltip"), language));
    m_openDbButton->setText(Strings::text(QStringLiteral("button.open_db"), language));
    m_exportButton->setText(Strings::text(QStringLiteral("button.export"), language));
    m_settingsButton->setText(Strings::text(QStringLiteral("button.settings"), language));

    m_titleFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.title"), language));
    m_authorFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.author"), language));
    m_genreFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.genre"), language));
    m_languageFilterEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.language"), language));
    m_pubYearFromEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_pub_from"), language));
    m_pubYearToEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_pub_to"), language));
    m_addedYearFromEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_added_from"), language));
    m_addedYearToEdit->setPlaceholderText(Strings::text(QStringLiteral("filter.year_added_to"), language));

    m_model->setHeaderLabels({
        Strings::text(QStringLiteral("table.select"), language),
        Strings::text(QStringLiteral("table.title"), language),
        Strings::text(QStringLiteral("table.author"), language),
        Strings::text(QStringLiteral("table.genre"), language),
        Strings::text(QStringLiteral("table.year_publication"), language),
        Strings::text(QStringLiteral("table.year_added"), language),
        Strings::text(QStringLiteral("table.language"), language),
        Strings::text(QStringLiteral("table.location"), language),
    });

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
    if (m_database.isOpen()) {
        parts << Strings::text(QStringLiteral("message.open_db"), language).arg(m_database.databasePath());
    } else {
        parts << Strings::text(QStringLiteral("status.ready"), language);
    }
    parts << Strings::text(QStringLiteral("status.books_in_view"), language).arg(m_model ? m_model->rowCount() : 0);
    if (m_model && m_model->checkedCount() > 0) {
        parts << Strings::text(QStringLiteral("status.selected"), language).arg(m_model->checkedCount());
    }
    m_statusLabel->setText(parts.join(QStringLiteral(" · ")));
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

void MainWindow::toggleRowExportByProxyIndex(const QModelIndex &index)
{
    if (!index.isValid() || index.column() == BookDatabase::SelectColumn) {
        return;
    }
    m_model->toggleRows({index.row()});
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

QString MainWindow::sanitizeFileName(const QString &value) const
{
    const QString forbidden = QStringLiteral("\\/:*?\"<>|");
    QString result = value.simplified();
    for (const QChar &character : forbidden) {
        result.replace(character, QStringLiteral("_"));
    }
    result = normalizePath(result);
    if (result.isEmpty()) {
        return QStringLiteral("Unknown");
    }
    return result;
}

QString MainWindow::buildExportPath(const BookRecord &record)
{
    const QString exportRoot = m_settings.exportFolder();
    QString relativePath = m_exportTemplate;
    relativePath.replace(QStringLiteral("%author"), sanitizeFileName(record.author));
    relativePath.replace(QStringLiteral("%title"), sanitizeFileName(record.title));
    relativePath.replace(QStringLiteral("%genre"), sanitizeFileName(record.genre));
    relativePath.replace(QStringLiteral("%series"), sanitizeFileName(record.series));
    relativePath.replace(QStringLiteral("%year"), intToText(record.yearOfPublication));
    relativePath = relativePath.trimmed();
    if (relativePath.isEmpty()) {
        return QString();
    }
    if (!relativePath.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive)) {
        relativePath += QStringLiteral(".fb2");
    }
    return QDir(exportRoot).filePath(relativePath);
}
