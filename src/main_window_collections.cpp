// Collections: several libraries, each with its own database and settings. One is active
// (Update, Tools, export settings act on it); any others can be shown in the same table.
// Two collections that use the same database file or the same (or nested) library folder
// are never open together.
#include "main_window.h"

#include "archive_scanner.h"
#include "book_details_panel.h"
#include "book_table_model.h"
#include "text_catalog.h"

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QTableView>
#include <QToolButton>
#include <QUrl>

namespace {

QString canonicalOrClean(const QString &path)
{
    if (path.isEmpty()) {
        return QString();
    }
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

bool insideOrSame(const QString &path, const QString &folder)
{
    return path == folder || path.startsWith(folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/'));
}

// Files the scanner indexes (books in any supported format and archives).
bool importable(const QString &path)
{
    return ArchiveScanner::isBookFile(path) || ArchiveScanner::isArchiveFile(path);
}

} // namespace

BookDatabase *MainWindow::databaseAt(int slot)
{
    if (slot == 0) {
        return &m_database;
    }
    return slot > 0 && slot <= int(m_extraDatabases.size()) ? m_extraDatabases[size_t(slot - 1)].get() : nullptr;
}

const BookDatabase *MainWindow::databaseAt(int slot) const
{
    return const_cast<MainWindow *>(this)->databaseAt(slot);
}

QString MainWindow::collectionLibraryPath(const QString &id) const
{
    QString path = m_settings.collectionValue(id, QStringLiteral("libraryPath")).toString();
    if (path.isEmpty()) {
        // Not remembered yet (collection made by an older version): ask its database.
        path = BookDatabase::readSettingFromFile(m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString(),
                                                 QStringLiteral("absoluteLibraryPath"));
    }
    return canonicalOrClean(path);
}

QString MainWindow::collectionConflict(const QString &first, const QString &second) const
{
    if (first == second) {
        return QString();
    }
    const QString firstName = m_settings.collectionName(first);
    const QString secondName = m_settings.collectionName(second);
    const QString firstDb = canonicalOrClean(m_settings.collectionValue(first, QStringLiteral("sqlitePath")).toString());
    const QString secondDb = canonicalOrClean(m_settings.collectionValue(second, QStringLiteral("sqlitePath")).toString());
    if (!firstDb.isEmpty() && firstDb == secondDb) {
        return tr2("collection.conflict_db").arg(firstName, secondName, firstDb);
    }
    const QString firstLibrary = collectionLibraryPath(first);
    const QString secondLibrary = collectionLibraryPath(second);
    if (!firstLibrary.isEmpty() && !secondLibrary.isEmpty()
        && (insideOrSame(firstLibrary, secondLibrary) || insideOrSame(secondLibrary, firstLibrary))) {
        return tr2("collection.conflict_library").arg(firstName, secondName, firstLibrary, secondLibrary);
    }
    return QString();
}

void MainWindow::closeExtraCollections()
{
    // The model and the details panel must forget the databases before they are closed.
    m_model->setExtraSources({});
    if (m_detailsPanel) {
        m_detailsPanel->setDatabase(m_database.isOpen() ? &m_database : nullptr);
    }
    m_extraDatabases.clear();
    m_extraIds.clear();
}

void MainWindow::openExtraCollections()
{
    closeExtraCollections();
    const QString current = m_settings.currentCollection();
    QStringList visible = m_settings.visibleCollections();
    QStringList warnings;
    QList<BookTableModel::Source> sources;
    QStringList opened{current};
    for (const QString &id : m_settings.visibleCollections()) {
        if (id == current || int(m_extraDatabases.size()) + 1 >= BookTableModel::kMaxSlots) {
            continue;
        }
        const QString path = m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString();
        if (path.isEmpty() || !QFileInfo::exists(path)) {
            continue;  // no database yet: nothing to show
        }
        QString conflict;
        for (const QString &other : std::as_const(opened)) {
            conflict = collectionConflict(other, id);
            if (!conflict.isEmpty()) {
                break;
            }
        }
        if (!conflict.isEmpty()) {
            warnings << conflict;
            visible.removeAll(id);
            continue;
        }
        auto database = std::make_unique<BookDatabase>();
        QString error;
        bool ok = database->open(path, &error);
        if (ok && database->needsMigration()) {
            runBusy(this, tr2("collection.menu"),
                    Strings::text(QStringLiteral("message.loading_database"), m_settings.language()).arg(QFileInfo(path).fileName()),
                    [&]() { ok = database->migrate(&error); });
        }
        if (!ok) {
            warnings << tr2("collection.open_failed").arg(m_settings.collectionName(id), error);
            continue;
        }
        const QString library = database->libraryRoot();
        if (!library.isEmpty()) {
            m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), library);
        }
        sources << BookTableModel::Source{database.get(), path, m_settings.collectionName(id)};
        m_extraDatabases.push_back(std::move(database));
        m_extraIds << id;
        opened << id;
    }
    m_settings.setVisibleCollections(visible);
    m_model->setSourceName(m_settings.collectionName());
    m_model->setExtraSources(sources);
    m_autoHiddenColumns.remove(BookDatabase::CollectionColumn);
    if (sources.isEmpty()) {
        m_autoHiddenColumns.insert(BookDatabase::CollectionColumn);
    }
    // The Format column only helps when a collection has more than FB2.
    bool severalFormats = false;
    for (int slot = 0; slot < m_model->sourceCount() && !severalFormats; ++slot) {
        const BookDatabase *database = databaseAt(slot);
        if (database && database->isOpen()) {
            const QStringList formats = database->formatsInUse();
            severalFormats = formats.size() > 1 || (formats.size() == 1 && formats.first() != QStringLiteral("fb2"));
        }
    }
    m_autoHiddenColumns.remove(BookDatabase::FormatColumn);
    if (!severalFormats) {
        m_autoHiddenColumns.insert(BookDatabase::FormatColumn);
    }
    applyColumnVisibility();
    // Watch the library folders and catch up with files added while the app was closed.
    setupFolderWatching();
    for (const QString &id : m_watchedRoots) {
        scheduleWatchedUpdate(id);
    }
    scheduleInsightsRebuild();
    if (!warnings.isEmpty()) {
        QMessageBox::warning(this, tr2("app.title"), warnings.join(QStringLiteral("\n\n")));
    }
}

// ---- collection list ----------------------------------------------------------------------------

void MainWindow::populateCollections()
{
    const QSignalBlocker blocker(m_collectionCombo);
    m_collectionCombo->clear();
    for (const QString &id : m_settings.collectionIds()) {
        m_collectionCombo->addItem(m_settings.collectionName(id), id);
    }
    m_collectionCombo->setCurrentIndex(qMax(0, m_collectionCombo->findData(m_settings.currentCollection())));
    const bool several = m_collectionCombo->count() > 1;
    m_collectionCombo->setVisible(several);
    m_collectionLabel->setVisible(several);
}

void MainWindow::populateCollectionsMenu()
{
    m_collectionsMenu->clear();
    const QString current = m_settings.currentCollection();
    const QStringList visible = m_settings.visibleCollections();
    QAction *title = m_collectionsMenu->addAction(tr2("collection.show"));
    title->setEnabled(false);
    for (const QString &id : m_settings.collectionIds()) {
        const bool hasDatabase = QFileInfo::exists(m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString());
        QString label = m_settings.collectionName(id);
        if (id == current) {
            label = tr2("collection.active").arg(label);
        } else if (!hasDatabase) {
            label = tr2("collection.no_database").arg(label);
        }
        QAction *action = m_collectionsMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(visible.contains(id));
        action->setEnabled(id != current && hasDatabase);  // the active one is always shown
        connect(action, &QAction::toggled, this, [this, id](bool on) { setCollectionVisible(id, on); });
    }
    m_collectionsMenu->addSeparator();
    QMenu *activate = m_collectionsMenu->addMenu(tr2("collection.make_active"));
    for (const QString &id : m_settings.collectionIds()) {
        QAction *action = activate->addAction(m_settings.collectionName(id), this, [this, id]() {
            switchCollection(m_collectionCombo->findData(id));
        });
        action->setCheckable(true);
        action->setChecked(id == current);
    }
    m_collectionsMenu->addSeparator();
    m_collectionsMenu->addAction(tr2("collection.new"), this, &MainWindow::newCollection);
    m_collectionsMenu->addAction(tr2("collection.rename"), this, &MainWindow::renameCollection);
    QAction *remove = m_collectionsMenu->addAction(tr2("collection.delete"), this, &MainWindow::deleteCollection);
    remove->setEnabled(m_settings.collectionIds().size() > 1);
    m_collectionsMenu->addSeparator();
    m_collectionsMenu->addAction(tr2("tools.import_files"), this, &MainWindow::importFiles);
    QAction *watch = m_collectionsMenu->addAction(tr2("watch.toggle").arg(m_settings.collectionName(current)));
    watch->setCheckable(true);
    watch->setChecked(watchEnabled(current));
    watch->setToolTip(tr2("watch.tooltip"));
    connect(watch, &QAction::toggled, this, [this, current](bool on) {
        m_settings.setCollectionValue(current, QStringLiteral("watchFolder"), on);
        setupFolderWatching();
        if (on) {
            scheduleWatchedUpdate(current);
        }
    });
    m_collectionsMenu->addAction(tr2("identical.menu"), this, &MainWindow::findIdenticalFiles);
}

void MainWindow::setCollectionVisible(const QString &id, bool visible)
{
    QStringList ids = m_settings.visibleCollections();
    if (visible) {
        for (const QString &other : std::as_const(ids)) {
            const QString conflict = collectionConflict(other, id);
            if (!conflict.isEmpty()) {
                QMessageBox::warning(this, tr2("app.title"), conflict);
                return;
            }
        }
        if (!ids.contains(id)) {
            ids << id;
        }
    } else {
        ids.removeAll(id);
    }
    m_settings.setVisibleCollections(ids);
    if (!m_database.isOpen()) {
        return;
    }
    openExtraCollections();
    populateGenreCombo();
    applyFilters();
    updateBooksInViewStatus();
}

void MainWindow::switchCollection(int index)
{
    const QString id = m_collectionCombo->itemData(index).toString();
    if (id.isEmpty() || (id == m_settings.currentCollection() && m_database.isOpen())) {
        m_collectionCombo->setCurrentIndex(qMax(0, m_collectionCombo->findData(m_settings.currentCollection())));
        return;
    }
    saveUiState();
    detachModel();
    m_model->setAsyncDatabasePath(QString());
    m_database.close();
    m_detailsPanel->setDatabase(nullptr);
    m_settings.setCurrentCollection(id);
    m_collectionCombo->setCurrentIndex(qMax(0, m_collectionCombo->findData(id)));
    m_exportTemplate = m_settings.exportPathTemplate();
    m_lastLibraryDirectory.clear();
    populatePresets();
    populateGroupCombo();
    updateBooksInViewStatus();
    if (!m_settings.sqlitePath().isEmpty() && QFileInfo::exists(m_settings.sqlitePath())) {
        startDatabaseLoad(m_settings.sqlitePath());
    } else {
        populateFolderCombo();
        updateStatus(tr2("collection.new_hint"));
    }
}

void MainWindow::newCollection()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr2("collection.new"), tr2("collection.name_prompt"),
                                               QLineEdit::Normal, QString(), &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    const QString id = m_settings.addCollection(name);
    // A new collection starts with the export settings of the active one.
    for (const char *key : {"exportFolder", "exportPathTemplate", "exportFormat", "writeMetadata"}) {
        const QVariant value = m_settings.collectionValue(m_settings.currentCollection(), QLatin1String(key));
        if (value.isValid()) {
            m_settings.setCollectionValue(id, QLatin1String(key), value);
        }
    }
    populateCollections();
    switchCollection(m_collectionCombo->findData(id));
}

void MainWindow::renameCollection()
{
    bool ok = false;
    const QString id = m_settings.currentCollection();
    const QString name = QInputDialog::getText(this, tr2("collection.rename"), tr2("collection.name_prompt"),
                                               QLineEdit::Normal, m_settings.collectionName(id), &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    m_settings.renameCollection(id, name);
    if (m_database.isOpen()) {
        // The web server shows this name too.
        m_database.setDatabaseSetting(QStringLiteral("collectionName"), name, nullptr);
    }
    m_model->setSourceName(name);
    populateCollections();
    m_model->reloadRows();
}

void MainWindow::deleteCollection()
{
    const QString id = m_settings.currentCollection();
    if (m_settings.collectionIds().size() <= 1
        || QMessageBox::question(this, tr2("app.title"),
                                 tr2("collection.delete_confirm").arg(m_settings.collectionName(id)))
            != QMessageBox::Yes) {
        return;
    }
    QStringList ids = m_settings.collectionIds();
    ids.removeOne(id);
    const QString next = ids.first();
    detachModel();
    m_database.close();
    m_settings.removeCollection(id);
    m_settings.setCurrentCollection(next);
    populateCollections();
    switchCollection(m_collectionCombo->findData(next));  // loads it: the database is closed
}

// ---- importing files ----------------------------------------------------------------------------

void MainWindow::importFiles()
{
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, tr2("tools.import_files"), QDir::homePath(),
        tr2("collection.import_filter")
            + QStringLiteral(" (*.fb2 *.epub *.pdf *.djvu *.djv *.mobi *.azw *.azw3 *.prc *.rtf *.doc *.docx *.chm *.zip)"));
    if (!paths.isEmpty()) {
        importPaths(paths);
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls()) {
        for (const QUrl &url : event->mimeData()->urls()) {
            if (url.isLocalFile() && (importable(url.toLocalFile()) || QFileInfo(url.toLocalFile()).isDir())) {
                event->acceptProposedAction();
                return;
            }
        }
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    QStringList paths;
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            paths << url.toLocalFile();
        }
    }
    if (!paths.isEmpty()) {
        event->acceptProposedAction();
        importPaths(paths);
    }
}

void MainWindow::importPaths(const QStringList &paths)
{
    const QString root = m_database.isOpen() ? m_database.libraryRoot() : QString();
    if (root.isEmpty() || !QDir(root).exists()) {
        QMessageBox::information(this, tr2("app.title"), tr2("collection.import_no_library"));
        return;
    }
    // Folders are imported with their sub-folders; only book files are copied.
    QStringList files;
    for (const QString &path : paths) {
        if (QFileInfo(path).isDir()) {
            QDirIterator it(path, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString file = it.next();
                if (importable(file)) {
                    files << file;
                }
            }
        } else if (importable(path)) {
            files << path;
        }
    }
    if (files.isEmpty()) {
        QMessageBox::information(this, tr2("app.title"), tr2("collection.import_nothing"));
        return;
    }
    // Into the folder chosen in the folder filter by default; any folder of the library.
    const QString suggested = QDir(root).filePath(m_folderCombo->currentData().toString());
    const QString target = QFileDialog::getExistingDirectory(this, tr2("collection.import_target").arg(files.size()),
                                                             QDir(suggested).exists() ? suggested : root);
    if (target.isEmpty()) {
        return;
    }
    const QString canonicalTarget = canonicalOrClean(target);
    if (!insideOrSame(canonicalTarget, canonicalOrClean(root))) {
        QMessageBox::warning(this, tr2("app.title"), tr2("collection.import_outside").arg(root));
        return;
    }
    int copied = 0;
    QStringList failed;
    for (const QString &file : std::as_const(files)) {
        if (insideOrSame(canonicalOrClean(file), canonicalOrClean(root))) {
            continue;  // already in the library: the update finds it
        }
        const QString destination = ArchiveScanner::uniqueFilePath(QDir(canonicalTarget).filePath(QFileInfo(file).fileName()));
        if (QFile::copy(file, destination)) {
            ++copied;
        } else {
            failed << QFileInfo(file).fileName();
        }
    }
    if (!failed.isEmpty()) {
        QMessageBox::warning(this, tr2("app.title"), tr2("collection.import_failed").arg(failed.join(QStringLiteral("\n"))));
    }
    updateStatus(tr2("collection.import_copied").arg(copied));
    updateDatabase();  // indexes the new files (the dialog shows what it found)
}

// ---- formats of one book ----------------------------------------------------------------------

void MainWindow::combineSelectedFormats()
{
    const QList<BookRecord> books = selectedBooks();
    if (books.size() < 2) {
        return;
    }
    BookDatabase *database = databaseOf(books.first());
    QVector<int> ids;
    for (const BookRecord &book : books) {
        if (book.collection == books.first().collection) {
            ids << book.id;
        }
    }
    QString error;
    if (!database || !database->setFormatLinks(ids, true, &error)) {
        QMessageBox::warning(this, tr2("app.title"), error);
        return;
    }
    m_model->refresh();
    updateStatus(tr2("message.formats_combined").arg(ids.size()));
}

void MainWindow::separateSelectedFormats()
{
    const QList<BookRecord> books = selectedBooks();
    QString error;
    for (const BookRecord &book : books) {
        BookDatabase *database = databaseOf(book);
        if (database && !book.formats.isEmpty() && !database->setFormatLinks({book.id}, false, &error)) {
            QMessageBox::warning(this, tr2("app.title"), error);
            return;
        }
    }
    m_model->refresh();
}
