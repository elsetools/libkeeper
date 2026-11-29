// Collections: several libraries, each with its own database and settings. One is active
// (Update, Tools, export settings act on it); any others can be shown in the same table.
// Two collections that use the same database file or the same (or nested) library folder
// are never open together.
#include "main_window.h"

#include "collection_dialog.h"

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
#include <QPushButton>
#include <QMessageBox>
#include <QMimeData>
#include <QSqlDatabase>
#include <QSqlQuery>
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
    updateCollectionsButton();
}

// "Collections" — or, with several, "Collections: <active>", since the button is where they are switched.
void MainWindow::updateCollectionsButton()
{
    if (!m_collectionsButton) {
        return;
    }
    QString text = tr2("collection.menu");
    if (m_collectionCombo && m_collectionCombo->count() > 1) {
        text += QStringLiteral(": ") + m_settings.collectionName(m_settings.currentCollection());
    }
    m_collectionsButton->setText(text);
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
    const QString currentName = m_settings.collectionName(current);
    QAction *update = m_collectionsMenu->addAction(tr2("collection.update").arg(currentName), this,
                                                   &MainWindow::updateDatabase);
    update->setToolTip(tr2("button.update_db_tooltip"));
    update->setEnabled(m_database.isOpen());
    m_collectionsMenu->addAction(tr2("collection.settings").arg(currentName), this, &MainWindow::editCollection);
    m_collectionsMenu->addSeparator();
    m_collectionsMenu->addAction(tr2("collection.new"), this, &MainWindow::newCollection);
    m_collectionsMenu->addAction(tr2("collection.open_db"), this, &MainWindow::openDatabase);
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
    populateLanguageCombo();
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

namespace {

// Reads a database file without changing it (read-only connection, no migration).
CollectionDialog::DatabaseInfo probeDatabase(const QString &path)
{
    CollectionDialog::DatabaseInfo info;
    if (!QFileInfo(path).isFile()) {
        return info;
    }
    const QString connection = QStringLiteral("libkeeper_probe_%1").arg(quintptr(&info));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
        db.setDatabaseName(path);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        if (db.open()) {
            info.exists = true;
            QSqlQuery query(db);
            if (query.exec(QStringLiteral("SELECT key, value FROM settings WHERE key IN "
                                          "('collectionName', 'absoluteLibraryPath')"))) {
                while (query.next()) {
                    if (query.value(0).toString() == QStringLiteral("collectionName")) {
                        info.collectionName = query.value(1).toString();
                    } else {
                        info.libraryPath = query.value(1).toString();
                    }
                }
            }
            if (query.exec(QStringLiteral("SELECT count(*) FROM books")) && query.next()) {
                info.bookCount = query.value(0).toLongLong();
            }
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(connection);
    return info;
}

QString samePath(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() ? info.canonicalFilePath() : QDir::cleanPath(info.absoluteFilePath());
}

} // namespace

void MainWindow::newCollection()
{
    CollectionDialog dialog(CollectionDialog::NewCollection, m_settings.language(), probeDatabase, this);
    const QString dbFolder = m_settings.sqlitePath().isEmpty() ? QDir::homePath()
                                                               : QFileInfo(m_settings.sqlitePath()).absolutePath();
    // The database goes next to the active one; choosing the books folder names it.
    dialog.setValues(QString(), QDir(dbFolder).filePath(QStringLiteral("collection.sqlite")), QString(), true);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const QString dbPath = dialog.databasePath();
    // The same database already is a collection: show that one.
    for (const QString &id : m_settings.collectionIds()) {
        const QString other = m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString();
        if (!other.isEmpty() && samePath(other) == samePath(dbPath)) {
            QMessageBox::information(this, tr2("app.title"),
                                     tr2("collection.already").arg(m_settings.collectionName(id)));
            populateCollections();
            switchCollection(m_collectionCombo->findData(id));
            return;
        }
    }
    const QString id = m_settings.addCollection(dialog.name());
    // A new collection starts with the export settings of the active one.
    for (const char *key : {"exportFolder", "exportPathTemplate", "exportFormat", "writeMetadata"}) {
        const QVariant value = m_settings.collectionValue(m_settings.currentCollection(), QLatin1String(key));
        if (value.isValid()) {
            m_settings.setCollectionValue(id, QLatin1String(key), value);
        }
    }
    m_settings.setCollectionValue(id, QStringLiteral("watchFolder"), dialog.watchFolder());
    m_settings.setCollectionValue(id, QStringLiteral("sqlitePath"), dbPath);
    if (!dialog.libraryPath().isEmpty()) {
        m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), dialog.libraryPath());
    }

    const CollectionDialog::DatabaseInfo info = probeDatabase(dbPath);
    populateCollections();
    if (!info.exists) {
        // New database: switch without loading, then create it and index the folder.
        m_settings.setCollectionValue(id, QStringLiteral("sqlitePath"), QString());
        switchCollection(m_collectionCombo->findData(id));
        indexCollection(dbPath, dialog.libraryPath(), dialog.threadCount(), true);
        return;
    }
    // Existing database whose books were moved: point it at the new folder first.
    if (!dialog.libraryPath().isEmpty() && !info.libraryPath.isEmpty()
        && samePath(info.libraryPath) != samePath(dialog.libraryPath())) {
        BookDatabase database;
        QString error;
        if (database.open(dbPath, &error) && !database.needsMigration()
            && !database.relocateLibrary(dialog.libraryPath(), &error)) {
            QMessageBox::warning(this, tr2("app.title"), tr2("collection.relocate_failed").arg(error));
        }
    }
    switchCollection(m_collectionCombo->findData(id));
}

void MainWindow::openDatabaseAsCollection(const QString &dbPath)
{
    for (const QString &id : m_settings.collectionIds()) {
        const QString other = m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString();
        if (!other.isEmpty() && samePath(other) == samePath(dbPath)) {
            if (id == m_settings.currentCollection() && m_database.isOpen()) {
                return;
            }
            populateCollections();
            switchCollection(m_collectionCombo->findData(id));
            return;
        }
    }
    const CollectionDialog::DatabaseInfo info = probeDatabase(dbPath);
    QString name = info.collectionName;
    if (name.isEmpty()) {
        name = QFileInfo(dbPath).completeBaseName();
    }
    // The active collection has no database yet: this file becomes its database.
    QString id = m_settings.currentCollection();
    const QString currentDb = m_settings.sqlitePath();
    if (!currentDb.isEmpty() && QFileInfo::exists(currentDb)) {
        id = m_settings.addCollection(name);
        for (const char *key : {"exportFolder", "exportPathTemplate", "exportFormat", "writeMetadata"}) {
            const QVariant value = m_settings.collectionValue(m_settings.currentCollection(), QLatin1String(key));
            if (value.isValid()) {
                m_settings.setCollectionValue(id, QLatin1String(key), value);
            }
        }
    }
    m_settings.setCollectionValue(id, QStringLiteral("sqlitePath"), dbPath);
    if (!info.libraryPath.isEmpty()) {
        m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), info.libraryPath);
    }
    populateCollections();
    if (id == m_settings.currentCollection()) {
        reloadActiveCollection();
    } else {
        switchCollection(m_collectionCombo->findData(id));
    }
}

void MainWindow::reloadActiveCollection()
{
    saveUiState();
    detachModel();
    m_model->setAsyncDatabasePath(QString());
    m_database.close();
    m_detailsPanel->setDatabase(nullptr);
    m_lastLibraryDirectory.clear();
    updateBooksInViewStatus();
    if (!m_settings.sqlitePath().isEmpty() && QFileInfo::exists(m_settings.sqlitePath())) {
        startDatabaseLoad(m_settings.sqlitePath());
    } else {
        populateFolderCombo();
        updateStatus(tr2("collection.new_hint"));
    }
}

void MainWindow::editCollection()
{
    if (m_backgroundUpdater) {
        QMessageBox::information(this, tr2("app.title"), tr2("watch.busy"));
        return;
    }
    const QString id = m_settings.currentCollection();
    const QString oldName = m_settings.collectionName(id);
    const QString oldDb = m_settings.sqlitePath();
    QString oldLibrary = m_database.isOpen() ? m_database.databaseSetting(QStringLiteral("absoluteLibraryPath")) : QString();
    if (oldLibrary.isEmpty()) {
        oldLibrary = collectionLibraryPath(id);
    }
    CollectionDialog dialog(CollectionDialog::EditCollection, m_settings.language(), probeDatabase, this);
    dialog.setValues(oldName, oldDb, oldLibrary, watchEnabled(id));
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    if (dialog.name() != oldName) {
        m_settings.renameCollection(id, dialog.name());
        if (m_database.isOpen()) {
            // The web server shows this name too.
            m_database.setDatabaseSetting(QStringLiteral("collectionName"), dialog.name(), nullptr);
        }
        m_model->setSourceName(dialog.name());
        populateCollections();
        m_model->reloadRows();
    }
    if (dialog.watchFolder() != watchEnabled(id)) {
        m_settings.setCollectionValue(id, QStringLiteral("watchFolder"), dialog.watchFolder());
        setupFolderWatching();
    }

    const QString newDb = dialog.databasePath();
    const QString newLibrary = dialog.libraryPath();
    const bool dbChanged = oldDb.isEmpty() || samePath(newDb) != samePath(oldDb);
    const bool libraryChanged = !newLibrary.isEmpty()
                                && (oldLibrary.isEmpty() || samePath(newLibrary) != samePath(oldLibrary));

    if (dialog.fullRebuild() || !QFileInfo::exists(newDb)) {
        // A new database file, or re-indexing from scratch.
        indexCollection(newDb, newLibrary.isEmpty() ? oldLibrary : newLibrary, dialog.threadCount(), true);
        return;
    }
    if (dbChanged) {
        for (const QString &other : m_settings.collectionIds()) {
            const QString path = m_settings.collectionValue(other, QStringLiteral("sqlitePath")).toString();
            if (other != id && !path.isEmpty() && samePath(path) == samePath(newDb)) {
                QMessageBox::warning(this, tr2("app.title"),
                                     tr2("collection.already").arg(m_settings.collectionName(other)));
                return;
            }
        }
        if (libraryChanged) {
            const CollectionDialog::DatabaseInfo info = probeDatabase(newDb);
            if (!info.libraryPath.isEmpty() && samePath(info.libraryPath) != samePath(newLibrary)) {
                BookDatabase database;
                QString error;
                if (database.open(newDb, &error) && !database.needsMigration()
                    && !database.relocateLibrary(newLibrary, &error)) {
                    QMessageBox::warning(this, tr2("app.title"), tr2("collection.relocate_failed").arg(error));
                }
            }
        }
        m_settings.setSqlitePath(newDb);
        if (!newLibrary.isEmpty()) {
            m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), newLibrary);
        }
        reloadActiveCollection();
        return;
    }
    if (libraryChanged && m_database.isOpen()) {
        QString error;
        if (m_database.relocateLibrary(newLibrary, &error)) {
            m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), newLibrary);
            m_lastLibraryDirectory = newLibrary;
            setupFolderWatching();
            updateStatus(tr2("collection.relocated").arg(QDir::toNativeSeparators(newLibrary)));
            m_model->reloadRows();
            return;
        }
        // The books are not (all) there: index the new folder instead.
        if (QMessageBox::question(this, tr2("app.title"), tr2("collection.reindex_question").arg(error))
            == QMessageBox::Yes) {
            m_settings.setCollectionValue(id, QStringLiteral("libraryPath"), newLibrary);
            runIncrementalUpdate(ArchiveScanner::canonicalDirectory(newLibrary), dialog.threadCount());
        }
    }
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
