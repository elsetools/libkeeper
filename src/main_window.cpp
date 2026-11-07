#include "main_window.h"

#include "create_db_dialog.h"
#include "archive_scanner.h"
#include "settings_dialog.h"
#include "text_catalog.h"
#include "scan_worker.h"
#include "scan_distribution.h"
#include "database_load_worker.h"

#include <QApplication>
#include <QDate>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QShortcut>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QProgressBar>
#include <QDialogButtonBox>
#include <QProgressDialog>
#include <QShowEvent>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QThread>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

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
    const QString initialDbFolder = m_lastLibraryDirectory.isEmpty()
                                       ? QDir::homePath()
                                       : QFileInfo(m_lastLibraryDirectory).absolutePath();
    const QString initialArchiveFolder = m_lastLibraryDirectory.isEmpty()
                                            ? QDir::homePath()
                                            : m_lastLibraryDirectory;

    CreateDbDialog dialog(m_settings, initialDbFolder, initialArchiveFolder, this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString databaseFolder = dialog.databaseFolder();
    const QString archiveFolder = dialog.archiveFolder();
    const QString dbFileName = dialog.databaseFileName();
    const bool fullRebuild = dialog.fullRebuild();
    const int requestedThreads = dialog.threadCount();

    const QString dbPath = QDir(databaseFolder).filePath(dbFileName);
    if (dbPath.isEmpty() || archiveFolder.isEmpty()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), m_settings.language()),
                             Strings::text(QStringLiteral("message.invalid_create_db"), m_settings.language()));
        return;
    }

    if (!QDir(databaseFolder).exists() && !QDir().mkpath(databaseFolder)) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), m_settings.language()),
                             Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language())
                                 .arg(QStringLiteral("Cannot create database folder.")));
        return;
    }

    QString errorMessage;
    if (!m_database.open(dbPath, &errorMessage)) {
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        return;
    }

    m_lastLibraryDirectory = archiveFolder;
    const bool hasHistory = !m_database.archivePathOptions().isEmpty();
    const bool isFullScanMode = fullRebuild || !hasHistory;
    const QStringList archivesToScan = isFullScanMode ? QStringList() : m_database.notFullyScannedArchives();

    if (!isFullScanMode && archivesToScan.isEmpty()) {
        updateStatus(Strings::text(QStringLiteral("message.no_changes"), m_settings.language()));
        QMessageBox::information(this,
                                 Strings::text(QStringLiteral("app.title"), m_settings.language()),
                                 Strings::text(QStringLiteral("message.scan_skipped"), m_settings.language()));
        return;
    }

    const QStringList filesToScan = ScanDistribution::normalizeAndUniqueFiles(
        ArchiveScanner::listScannableFiles(archiveFolder, archivesToScan));
    if (filesToScan.isEmpty()) {
        updateStatus(Strings::text(QStringLiteral("message.no_changes"), m_settings.language()));
        QMessageBox::information(this,
                                 Strings::text(QStringLiteral("app.title"), m_settings.language()),
                                 Strings::text(QStringLiteral("message.scan_skipped"), m_settings.language()));
        return;
    }

    const int threadCount = qBound(1, requestedThreads, filesToScan.size());
    const QVector<QStringList> filesByThread = ScanDistribution::splitFilesByThread(filesToScan, threadCount);

    auto *dialogWindow = new QDialog(this);
    dialogWindow->setWindowTitle(Strings::text(QStringLiteral("dialog.scan_progress"), m_settings.language()));
    dialogWindow->setWindowModality(Qt::ApplicationModal);
    dialogWindow->setMinimumWidth(640);

    auto *layout = new QVBoxLayout(dialogWindow);
    auto *statusLabel = new QLabel(Strings::text(QStringLiteral("message.scan_running"), m_settings.language()), dialogWindow);
    auto *progressBar = new QProgressBar(dialogWindow);
    progressBar->setRange(0, filesToScan.size() + 1);
    progressBar->setValue(0);
    auto *threadStatusLabel = new QLabel(dialogWindow);
    threadStatusLabel->setWordWrap(true);

    auto *buttonBox = new QDialogButtonBox(dialogWindow);
    QPushButton *stopButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.stop"), m_settings.language()),
                                                  QDialogButtonBox::ActionRole);
    QPushButton *cancelButton = buttonBox->addButton(Strings::text(QStringLiteral("settings.cancel"), m_settings.language()),
                                                    QDialogButtonBox::RejectRole);

    layout->addWidget(statusLabel);
    layout->addWidget(progressBar);
    layout->addWidget(threadStatusLabel);
    layout->addWidget(buttonBox);

    QVector<int> processedByThread(threadCount, 0);
    QVector<int> totalByThread(threadCount, 0);
    QVector<QString> currentByThread(threadCount, QStringLiteral("—"));
    QList<ScanResult> partialResults(threadCount);
    QVector<QThread *> threads(threadCount);
    QVector<ScanWorker *> workers(threadCount);
    bool cancelRequested = false;
    bool stopRequested = false;
    int completedWorkers = 0;
    QString currentFileForStatus;

    auto updateProgress = [&, this]() {
        int globalProcessed = 0;
        QStringList threadLines;
        for (int index = 0; index < threadCount; ++index) {
            globalProcessed += processedByThread[index];
            const QString currentFile = currentByThread[index];
            const int processed = processedByThread[index];
            const int total = totalByThread[index];
            threadLines << Strings::text(QStringLiteral("message.thread_progress"), m_settings.language())
                             .arg(index + 1)
                             .arg(processed)
                             .arg(total)
                             .arg(currentFile);
        }
        if (globalProcessed > filesToScan.size()) {
            globalProcessed = filesToScan.size();
        }
        progressBar->setValue(globalProcessed);
        threadStatusLabel->setText(threadLines.join(QChar::LineFeed));
        statusLabel->setText(Strings::text(QStringLiteral("message.scan_progress"), m_settings.language())
                                .arg(globalProcessed)
                                .arg(filesToScan.size())
                                .arg(currentFileForStatus));
    };

    auto finalizeDatabase = [&, this, statusLabel, progressBar, filesToScan, dbPath, archiveFolder, fullRebuild]() mutable {
        if (cancelRequested) {
            updateStatus(Strings::text(QStringLiteral("message.scan_canceled"), m_settings.language()));
            dialogWindow->accept();
            return;
        }

        statusLabel->setText(Strings::text(QStringLiteral("message.index_build"), m_settings.language()));
        progressBar->setValue(filesToScan.size());

        QList<BookRecord> books;
        QList<ScannedArchiveRecord> scannedArchives;
        QStringList warnings;
        for (const ScanResult &result : partialResults) {
            books << result.books;
            scannedArchives << result.scannedArchives;
            warnings << result.warnings;
        }

        if (!m_database.replaceBooks(books, scannedArchives, fullRebuild, archiveFolder, &errorMessage)) {
            QMessageBox::critical(this,
                                  Strings::text(QStringLiteral("app.title"), m_settings.language()),
                                  Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
            dialogWindow->accept();
            return;
        }

        m_settings.setSqlitePath(dbPath);
        m_settings.setCollectionName(QFileInfo(archiveFolder).fileName());
        m_exportTemplate = m_settings.exportPathTemplate();
        m_database.setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), archiveFolder, &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("sqlitePath"), dbPath, &errorMessage);
        populateBooksTable();

        progressBar->setValue(filesToScan.size() + 1);
        const QString createdMessage = Strings::text(QStringLiteral("message.db_created"), m_settings.language()).arg(books.size());
        updateStatus(createdMessage);

        if (!warnings.isEmpty()) {
            QMessageBox::warning(
                this,
                Strings::text(QStringLiteral("app.title"), m_settings.language()),
                Strings::text(QStringLiteral("message.scan_warning"), m_settings.language()).arg(warnings.join(QStringLiteral("\n"))));
        }

        if (books.isEmpty()) {
            updateStatus(Strings::text(QStringLiteral("message.scan_failed"), m_settings.language()));
        }

        dialogWindow->accept();
    };

    auto onWorkerDone = [&, this]() {
        if (completedWorkers < threadCount) {
            return;
        }
        finalizeDatabase();
    };

    for (int threadIndex = 0; threadIndex < threadCount; ++threadIndex) {
        auto *thread = new QThread(this);
        auto *worker = new ScanWorker(threadIndex, archiveFolder, filesByThread[threadIndex], nullptr);
        worker->moveToThread(thread);
        threads[threadIndex] = thread;
        workers[threadIndex] = worker;

        connect(thread, &QThread::started, worker, &ScanWorker::start);
        connect(worker, &ScanWorker::progressUpdated, this,
                [&, this](int threadId, int processed, int total, const QString &currentFile) {
                    processedByThread[threadId] = processed;
                    totalByThread[threadId] = total;
                    currentByThread[threadId] = QFileInfo(currentFile).fileName();
                    currentFileForStatus = currentByThread[threadId];
                    updateProgress();
                });

        connect(worker, &ScanWorker::finished, this, [&, this, threadIndex, thread](const ScanResult &scanResult) {
            partialResults[threadIndex] = scanResult;
            ++completedWorkers;
            thread->quit();
            onWorkerDone();
        });
        connect(worker, &ScanWorker::stopped, this, [&, this, threadIndex, thread](const ScanResult &scanResult) {
            partialResults[threadIndex] = scanResult;
            ++completedWorkers;
            thread->quit();
            onWorkerDone();
        });
        connect(worker, &ScanWorker::canceled, this, [&, this, threadIndex, thread]() {
            ++completedWorkers;
            cancelRequested = true;
            thread->quit();
            onWorkerDone();
        });
        connect(thread, &QThread::finished, worker, &ScanWorker::deleteLater);
        connect(thread, &QThread::finished, thread, &QThread::deleteLater);
        thread->start();
    }

    connect(stopButton, &QPushButton::clicked, this, [&, this]() {
        if (stopRequested) {
            return;
        }
        stopRequested = true;
        stopButton->setEnabled(false);
        cancelButton->setEnabled(true);
        for (ScanWorker *worker : workers) {
            if (worker) {
                worker->requestStop();
            }
        }
    });

    connect(cancelButton, &QPushButton::clicked, this, [&, this]() {
        cancelRequested = true;
        stopButton->setEnabled(false);
        cancelButton->setEnabled(false);
        for (ScanWorker *worker : workers) {
            if (worker) {
                worker->requestCancel();
            }
        }
    });

    updateProgress();
    dialogWindow->exec();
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

    QString errorMessage;
    if (!m_database.open(dbPath, &errorMessage)) {
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        return;
    }

    m_settings.setSqlitePath(dbPath);
    const QString collectionName = m_database.databaseSetting(QStringLiteral("collectionName"), QFileInfo(dbPath).completeBaseName());
    const QString absoluteLibraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"), QFileInfo(dbPath).absolutePath());
    m_settings.setCollectionName(collectionName);
    if (!absoluteLibraryPath.isEmpty()) {
        m_lastLibraryDirectory = absoluteLibraryPath;
    } else {
        m_lastLibraryDirectory = QFileInfo(dbPath).absolutePath();
    }
    const QString storedTemplate = m_database.databaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate());
    m_settings.setExportPathTemplate(storedTemplate);
    m_exportTemplate = storedTemplate;
    if (m_settings.exportFolder().isEmpty()) {
        m_settings.setExportFolder(QDir(m_lastLibraryDirectory).filePath(QStringLiteral("export")));
    }
    m_lastLibraryDirectory = m_lastLibraryDirectory.isEmpty() ? QFileInfo(dbPath).absolutePath() : m_lastLibraryDirectory;
    populateBooksTable();
    updateOpenDatabaseStatus(dbPath);
}

void MainWindow::exportSelectedBooks()
{
    const QString exportFolder = m_settings.exportFolder();
    if (exportFolder.isEmpty()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), m_settings.language()),
                             Strings::text(QStringLiteral("message.no_export_folder"), m_settings.language()));
        return;
    }

    const QDir dir(exportFolder);
    if (!dir.exists()) {
        QMessageBox::warning(this,
                             Strings::text(QStringLiteral("app.title"), m_settings.language()),
                             Strings::text(QStringLiteral("message.no_export_folder"), m_settings.language()));
        return;
    }

    int exportedCount = 0;
    QStringList failures;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        const QStandardItem *checkItem = m_model->item(row, 0);
        if (!checkItem || checkItem->checkState() != Qt::Checked) {
            continue;
        }

        BookRecord record;
        record.title = checkItem->data(TitleRole).toString();
        record.author = checkItem->data(AuthorRole).toString();
        record.genre = checkItem->data(GenreRole).toString();
        record.yearOfPublication = checkItem->data(YearPublicationRole).toInt();
        record.series = checkItem->data(SeriesRole).toString();
        record.archivePath = checkItem->data(ArchivePathRole).toString();
        record.entryPath = checkItem->data(EntryPathRole).toString();

        const QString destinationPath = buildExportPath(record);
        if (destinationPath.isEmpty()) {
            failures << QStringLiteral("No export filename for record: %1").arg(record.title);
            continue;
        }

        QString errorMessage;
        if (!ArchiveScanner::exportBook(record, destinationPath, &errorMessage)) {
            failures << errorMessage;
            continue;
        }

        const_cast<QStandardItem *>(checkItem)->setCheckState(Qt::Unchecked);
        ++exportedCount;
    }

    if (exportedCount == 0 && failures.isEmpty()) {
        updateStatus(Strings::text(QStringLiteral("message.nothing_selected"), m_settings.language()));
        return;
    }

    if (!failures.isEmpty()) {
        QMessageBox::warning(
            this,
            Strings::text(QStringLiteral("app.title"), m_settings.language()),
            Strings::text(QStringLiteral("message.export_failed"), m_settings.language()).arg(failures.join(QStringLiteral("\n"))));
    }

    updateStatus(Strings::text(QStringLiteral("message.export_done"), m_settings.language()).arg(exportedCount));
}

void MainWindow::openSettings()
{
    QString errorMessage;
    SettingsDialog dialog(m_settings, this);
    dialog.setLanguageContext(m_settings.language());
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    m_settings.setCollectionName(dialog.collectionName());
    m_settings.setExportFolder(dialog.exportFolder());
    m_settings.setExportPathTemplate(dialog.exportPathTemplate());
    m_settings.setTheme(dialog.theme());
    m_settings.setLanguage(dialog.language());
    m_settings.setSqlitePath(dialog.sqlitePath());
    m_exportTemplate = m_settings.exportPathTemplate();
    m_settings.applyTheme(*qApp);
    if (m_database.databasePath() == m_settings.sqlitePath()) {
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), m_settings.collectionName(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("absoluteLibraryPath"), QFileInfo(m_settings.sqlitePath()).absolutePath(), &errorMessage);
        m_database.setDatabaseSetting(QStringLiteral("sqlitePath"), m_settings.sqlitePath(), &errorMessage);
    }
    retranslateUi();
    populateBooksTable();
}

void MainWindow::applyFilters()
{
    m_proxyModel->setTitleFilter(m_titleFilterEdit->text().trimmed());
    m_proxyModel->setAuthorFilter(m_authorFilterEdit->text().trimmed());
    m_proxyModel->setGenreFilter(m_genreFilterEdit->text().trimmed());
    m_proxyModel->setLanguageFilter(m_languageFilterEdit->text().trimmed());
    m_proxyModel->setPublicationYearFromFilter(m_pubYearFromEdit->text().trimmed());
    m_proxyModel->setPublicationYearToFilter(m_pubYearToEdit->text().trimmed());
    m_proxyModel->setAddedYearFromFilter(m_addedYearFromEdit->text().trimmed());
    m_proxyModel->setAddedYearToFilter(m_addedYearToEdit->text().trimmed());
    updateBooksInViewStatus();
}

void MainWindow::buildUi()
{
    auto *centralWidget = new QWidget(this);
    auto *rootLayout = new QVBoxLayout(centralWidget);

    auto *buttonLayout = new QHBoxLayout;
    m_createDbButton = new QPushButton(centralWidget);
    m_openDbButton = new QPushButton(centralWidget);
    m_exportButton = new QPushButton(centralWidget);
    m_settingsButton = new QPushButton(centralWidget);

    buttonLayout->addWidget(m_createDbButton);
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
    filtersLayout->addWidget(m_titleFilterEdit);
    filtersLayout->addWidget(m_authorFilterEdit);
    filtersLayout->addWidget(m_genreFilterEdit);
    filtersLayout->addWidget(m_languageFilterEdit);
    filtersLayout->addWidget(m_pubYearFromEdit);
    filtersLayout->addWidget(m_pubYearToEdit);
    filtersLayout->addWidget(m_addedYearFromEdit);
    filtersLayout->addWidget(m_addedYearToEdit);

    m_model = new QStandardItemModel(this);
    m_proxyModel = new BooksFilterProxyModel(this);
    m_proxyModel->setSourceModel(m_model);
    m_model->setColumnCount(8);

    m_tableView = new QTableView(centralWidget);
    m_tableView->setModel(m_proxyModel);
    m_tableView->setAlternatingRowColors(true);
    m_tableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tableView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tableView->setSortingEnabled(true);
    m_tableView->horizontalHeader()->setStretchLastSection(true);
    m_tableView->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_tableView->horizontalHeader()->setSortIndicatorShown(true);
    m_tableView->verticalHeader()->setVisible(false);
    const int authorColumnSymbols = 40;
    const int authorWidth = QFontMetrics(font()).horizontalAdvance(QStringLiteral("W")) * authorColumnSymbols
        + 18;
    m_tableView->setColumnWidth(2, authorWidth);

    m_statusLabel = new QLabel(centralWidget);
    auto *statusLayout = new QHBoxLayout;
    statusLayout->addWidget(m_statusLabel);
    statusLayout->addStretch();

    rootLayout->addLayout(buttonLayout);
    rootLayout->addLayout(filtersLayout);
    rootLayout->addWidget(m_tableView);
    rootLayout->addLayout(statusLayout);

    setCentralWidget(centralWidget);
    resize(1320, 760);

    connect(m_createDbButton, &QPushButton::clicked, this, &MainWindow::createDatabase);
    connect(m_openDbButton, &QPushButton::clicked, this, &MainWindow::openDatabase);
    connect(m_exportButton, &QPushButton::clicked, this, &MainWindow::exportSelectedBooks);
    connect(m_settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    connect(m_titleFilterEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_authorFilterEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_genreFilterEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_languageFilterEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_pubYearFromEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_pubYearToEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_addedYearFromEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);
    connect(m_addedYearToEdit, &QLineEdit::textChanged, this, &MainWindow::applyFilters);

    auto *toggleSelectionShortcut = new QShortcut(QKeySequence(Qt::Key_Space), m_tableView);
    toggleSelectionShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(toggleSelectionShortcut, &QShortcut::activated, this, &MainWindow::toggleSelectedRowsForExport);

    connect(m_tableView, &QTableView::doubleClicked, this, [this](const QModelIndex &proxyIndex) {
        toggleRowExportByProxyIndex(proxyIndex);
    });
}

void MainWindow::loadSavedDatabase()
{
    if (m_settings.sqlitePath().isEmpty()) {
        updateStatus(Strings::text(QStringLiteral("status.ready"), m_settings.language()));
        return;
    }

    if (m_loadingProgressDialog) {
        m_loadingProgressDialog->close();
        m_loadingProgressDialog->deleteLater();
        m_loadingProgressDialog = nullptr;
    }

    const QString databaseFileName = QFileInfo(m_settings.sqlitePath()).fileName();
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
    qApp->processEvents();

    QString errorMessage;
    if (!m_database.open(m_settings.sqlitePath(), &errorMessage)) {
        progressDialog->close();
        progressDialog->deleteLater();
        m_loadingProgressDialog = nullptr;
        return;
    }

    progressDialog->setLabelText(Strings::text(QStringLiteral("message.loading_database"), m_settings.language())
                                   .arg(QFileInfo(m_settings.sqlitePath()).fileName()));
    qApp->processEvents();

    const QString collectionName = m_database.databaseSetting(QStringLiteral("collectionName"), QFileInfo(m_settings.sqlitePath()).completeBaseName());
    m_settings.setCollectionName(collectionName);
    const QString storedTemplate = m_database.databaseSetting(QStringLiteral("exportPathTemplate"), m_settings.exportPathTemplate());
    m_settings.setExportPathTemplate(storedTemplate);
    m_exportTemplate = storedTemplate;
    const QString absoluteLibraryPath = m_database.databaseSetting(QStringLiteral("absoluteLibraryPath"), m_lastLibraryDirectory);
    if (!absoluteLibraryPath.isEmpty()) {
        m_lastLibraryDirectory = absoluteLibraryPath;
    } else {
        m_lastLibraryDirectory = QFileInfo(m_settings.sqlitePath()).absolutePath();
    }
    auto *thread = new QThread(this);
    auto *worker = new DatabaseLoadWorker(m_settings.sqlitePath());
    worker->moveToThread(thread);

    connect(thread, &QThread::started, worker, &DatabaseLoadWorker::start);
    connect(worker, &DatabaseLoadWorker::loadFinished, this, &MainWindow::onDatabaseLoadFinished, Qt::QueuedConnection);
    connect(worker, &DatabaseLoadWorker::loadFinished, thread, &QThread::quit, Qt::QueuedConnection);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QThread::deleteLater);

    connect(worker,
            &DatabaseLoadWorker::progressUpdated,
            this,
            [this, databaseFileName](int loadedRows, int totalRows) {
                if (!m_loadingProgressDialog) {
                    return;
                }
                auto *progressDialog = m_loadingProgressDialog;
                if (totalRows > 0) {
                    if (progressDialog->minimum() != 0 || progressDialog->maximum() != totalRows) {
                        progressDialog->setRange(0, totalRows);
                    }
                    progressDialog->setValue(qBound(0, loadedRows, totalRows));
                    progressDialog->setLabelText(Strings::text(QStringLiteral("message.loading_database_progress"),
                                                              m_settings.language())
                                                     .arg(loadedRows)
                                                     .arg(totalRows));
                } else {
                    progressDialog->setRange(0, 0);
                    progressDialog->setLabelText(
                        Strings::text(QStringLiteral("message.loading_database"), m_settings.language()).arg(databaseFileName));
                }
                if (!progressDialog->wasCanceled()) {
                    progressDialog->show();
                }
            },
            Qt::QueuedConnection);

    thread->start();
}

void MainWindow::retranslateUi()
{
    const AppLanguage language = m_settings.language();

    setWindowTitle(Strings::text(QStringLiteral("app.title"), language));
    m_createDbButton->setText(Strings::text(QStringLiteral("button.create_db"), language));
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

    m_model->setHorizontalHeaderLabels({
        Strings::text(QStringLiteral("table.select"), language),
        Strings::text(QStringLiteral("table.title"), language),
        Strings::text(QStringLiteral("table.author"), language),
        Strings::text(QStringLiteral("table.genre"), language),
        Strings::text(QStringLiteral("table.year_publication"), language),
        Strings::text(QStringLiteral("table.year_added"), language),
        Strings::text(QStringLiteral("table.language"), language),
        Strings::text(QStringLiteral("table.location"), language),
    });

    if (!m_database.databasePath().isEmpty()) {
        updateOpenDatabaseStatus(m_database.databasePath());
    } else {
        updateStatus(Strings::text(QStringLiteral("status.ready"), language));
    }
}

void MainWindow::onDatabaseLoadFinished(const QList<BookRecord> &books, const QString &errorMessage)
{
    if (m_loadingProgressDialog) {
        m_loadingProgressDialog->close();
        m_loadingProgressDialog->deleteLater();
        m_loadingProgressDialog = nullptr;
    }

    if (!errorMessage.isEmpty()) {
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        return;
    }

    populateBooksTable(books);
    updateOpenDatabaseStatus(m_settings.sqlitePath());
}

void MainWindow::populateBooksTable(const QList<BookRecord> &books)
{
    m_model->removeRows(0, m_model->rowCount());
    for (const BookRecord &book : books) {
        auto *checkItem = new QStandardItem;
        checkItem->setCheckable(true);
        checkItem->setCheckState(Qt::Unchecked);
        checkItem->setEditable(false);
        checkItem->setData(book.archivePath, ArchivePathRole);
        checkItem->setData(book.entryPath, EntryPathRole);
        checkItem->setData(book.title, TitleRole);
        checkItem->setData(book.author, AuthorRole);
        checkItem->setData(book.genre, GenreRole);
        checkItem->setData(book.yearOfPublication, YearPublicationRole);
        checkItem->setData(book.yearAddedToLibrary, YearAddedRole);
        checkItem->setData(book.series, SeriesRole);

        QList<QStandardItem *> rowItems;
        rowItems << checkItem
                 << new QStandardItem(book.title)
                 << new QStandardItem(book.author)
                 << new QStandardItem(book.genre)
                 << new QStandardItem(intToText(book.yearOfPublication))
                 << new QStandardItem(intToText(book.yearAddedToLibrary))
                 << new QStandardItem(book.language)
                 << new QStandardItem(book.entryPath.isEmpty()
                                          ? book.archivePath
                                          : QStringLiteral("%1 :: %2").arg(book.archivePath, ArchiveScanner::displayEntryPath(book.entryPath)));

        for (int column = 1; column < rowItems.size(); ++column) {
            rowItems[column]->setEditable(false);
        }

        m_model->appendRow(rowItems);
    }

    retranslateUi();
    updateBooksInViewStatus();
}

void MainWindow::populateBooksTable()
{
    QString errorMessage;
    const QList<BookRecord> books = m_database.loadBooks(&errorMessage);
    if (!errorMessage.isEmpty()) {
        QMessageBox::critical(this,
                              Strings::text(QStringLiteral("app.title"), m_settings.language()),
                              Strings::text(QStringLiteral("message.db_open_failed"), m_settings.language()).arg(errorMessage));
        return;
    }

    populateBooksTable(books);
}

void MainWindow::updateStatus(const QString &message)
{
    m_statusLabel->setText(message);
}

void MainWindow::updateBooksInViewStatus()
{
    const int booksInView = m_proxyModel ? m_proxyModel->rowCount() : 0;
    updateStatus(Strings::text(QStringLiteral("status.books_in_view"), m_settings.language()).arg(booksInView));
}

void MainWindow::updateOpenDatabaseStatus(const QString &databasePath)
{
    const QString openedMessage = Strings::text(QStringLiteral("message.open_db"), m_settings.language()).arg(databasePath);
    const QString booksMessage = Strings::text(QStringLiteral("status.books_in_view"), m_settings.language())
                                    .arg(m_proxyModel ? m_proxyModel->rowCount() : 0);
    updateStatus(QStringLiteral("%1 (%2)").arg(openedMessage, booksMessage));
}

void MainWindow::toggleSelectedRowsForExport()
{
    if (!m_tableView || !m_proxyModel || !m_model) {
        return;
    }

    const auto *selectionModel = m_tableView->selectionModel();
    const QList<QModelIndex> selectedRows = selectionModel ? selectionModel->selectedRows() : QList<QModelIndex>{};
    if (selectedRows.isEmpty()) {
        return;
    }

    bool hasUnchecked = false;
    for (const QModelIndex &proxyIndex : selectedRows) {
        const QModelIndex sourceIndex = m_proxyModel->mapToSource(proxyIndex);
        const QStandardItem *checkItem = m_model->item(sourceIndex.row(), 0);
        if (checkItem && checkItem->checkState() != Qt::Checked) {
            hasUnchecked = true;
            break;
        }
    }

    const Qt::CheckState targetState = hasUnchecked ? Qt::Checked : Qt::Unchecked;
    for (const QModelIndex &proxyIndex : selectedRows) {
        const QModelIndex sourceIndex = m_proxyModel->mapToSource(proxyIndex);
        QStandardItem *checkItem = m_model->item(sourceIndex.row(), 0);
        if (!checkItem) {
            continue;
        }
        checkItem->setCheckState(targetState);
    }
}

void MainWindow::toggleRowExportByProxyIndex(const QModelIndex &proxyIndex)
{
    if (!proxyIndex.isValid() || proxyIndex.column() == 0 || !m_proxyModel || !m_model) {
        return;
    }

    const QModelIndex sourceIndex = m_proxyModel->mapToSource(proxyIndex);
    QStandardItem *checkItem = m_model->item(sourceIndex.row(), 0);
    if (!checkItem) {
        return;
    }

    checkItem->setCheckState(checkItem->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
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
    if (!relativePath.endsWith(QStringLiteral(".fb2"), Qt::CaseInsensitive)) {
        relativePath += QStringLiteral(".fb2");
    }

    if (relativePath.isEmpty()) {
        return QString();
    }

    relativePath = relativePath.trimmed();
    return QDir(exportRoot).filePath(relativePath);
}
