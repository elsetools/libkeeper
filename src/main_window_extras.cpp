// Features that work across collections: "also in another collection" marks, genre
// suggestions, reading history, folder watching (automatic indexing), identical-file search
// and the table's column menu.
#include "main_window.h"

#include "archive_scanner.h"
#include "book_details_panel.h"
#include "book_table_model.h"
#include "collection_insights.h"
#include "fulltext_index.h"
#include "genre_catalog.h"
#include "text_catalog.h"
#include "zip_reader.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QUuid>
#include <QTableView>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace {

constexpr int kMaxWatchedFolders = 4000;
constexpr int kWatchDelayMs = 8000;

QString genreReasonText(const QStringList &reasons, AppLanguage language)
{
    QStringList parts;
    for (const QString &reason : reasons) {
        parts << Strings::text(QStringLiteral("suggest.reason_") + reason, language);
    }
    return parts.join(QStringLiteral(", "));
}

} // namespace

// ---- collections ↔ model slots -------------------------------------------------------------------

QString MainWindow::collectionIdAt(int slot) const
{
    return slot == 0 ? m_settings.currentCollection() : m_extraIds.value(slot - 1);
}

int MainWindow::slotOfCollection(const QString &id) const
{
    if (id == m_settings.currentCollection()) {
        return m_database.isOpen() ? 0 : -1;
    }
    const int index = int(m_extraIds.indexOf(id));
    return index < 0 ? -1 : index + 1;
}

// ---- insights: books in several collections, genre statistics ------------------------------------

void MainWindow::scheduleInsightsRebuild()
{
    if (m_insightsTimer) {
        m_insightsTimer->start();
    }
}

void MainWindow::rebuildInsights()
{
    QList<CollectionInsights::Source> sources;
    QStringList signature;
    for (const QString &id : m_settings.collectionIds()) {
        const QString path = m_settings.collectionValue(id, QStringLiteral("sqlitePath")).toString();
        const QFileInfo info(path);
        if (path.isEmpty() || !info.exists()) {
            continue;
        }
        sources << CollectionInsights::Source{id, m_settings.collectionName(id), path};
        const QFileInfo wal(path + QStringLiteral("-wal"));
        signature << QStringLiteral("%1|%2|%3|%4|%5")
                         .arg(id, info.canonicalFilePath())
                         .arg(info.lastModified().toMSecsSinceEpoch())
                         .arg(wal.exists() ? wal.lastModified().toMSecsSinceEpoch() : 0)
                         .arg(wal.exists() ? wal.size() : 0);
    }
    const QString joined = signature.join(QLatin1Char('\n'));
    if (m_insightsWatcher->isRunning()) {
        m_insightsCancel->store(true);
        m_insightsRebuildPending = true;
        return;
    }
    if (joined == m_insightsSignature && m_insights) {
        return;
    }
    m_insightsSignature = joined;
    m_insightsCancel = std::make_shared<std::atomic_bool>(false);
    const auto cancel = m_insightsCancel;
    m_insightsWatcher->setFuture(QtConcurrent::run([sources, cancel]() {
        return CollectionInsights::build(sources, cancel.get());
    }));
}

void MainWindow::onInsightsReady()
{
    const std::shared_ptr<const CollectionInsights> result = m_insightsWatcher->result();
    if (m_insightsRebuildPending) {
        m_insightsRebuildPending = false;
        m_insightsSignature.clear();
        QTimer::singleShot(0, this, &MainWindow::rebuildInsights);
    }
    if (!result) {
        return;
    }
    m_insights = result;
    m_alsoInSets.clear();
    bool anyMatch = false;
    for (const CollectionInsights::Source &source : result->sources()) {
        auto ids = std::make_shared<const QSet<int>>(result->idsAlsoElsewhere(source.collectionId));
        anyMatch = anyMatch || !ids->isEmpty();
        m_alsoInSets.insert(source.collectionId, ids);
    }
    m_autoHiddenColumns.remove(BookDatabase::AlsoInColumn);
    if (!anyMatch) {
        m_autoHiddenColumns.insert(BookDatabase::AlsoInColumn);
    }
    applyColumnVisibility();
    if (m_alsoInCombo && m_alsoInCombo->currentIndex() > 0) {
        m_model->refresh();
    } else {
        m_model->refreshDisplayedValues();
    }
    onCurrentBookChanged();
}

QString MainWindow::alsoInText(const BookRecord &book, bool withFormats) const
{
    if (!m_insights) {
        return {};
    }
    const QString id = collectionIdAt(book.collection);
    if (!m_insights->isAlsoElsewhere(id, book.id)) {
        return {};
    }
    QStringList names;
    for (const auto &other : m_insights->alsoIn(id, book)) {
        const QString name = m_settings.collectionName(other.first);
        names << (withFormats && !other.second.isEmpty() ? QStringLiteral("%1 (%2)").arg(name, other.second) : name);
    }
    return names.join(QStringLiteral(", "));
}

BookFilter MainWindow::adjustFilterForSlot(int slot, const BookFilter &filter) const
{
    BookFilter adjusted = filter;
    // Groups are per collection: the same group elsewhere is the one with the same name.
    if (slot != 0 && filter.groupId > 0 && filter.groupId != 1) {
        adjusted.groupId = std::numeric_limits<int>::max();  // no such group: no books
        if (const BookDatabase *database = databaseAt(slot)) {
            for (const UserGroup &group : database->groups()) {
                if (group.name == filter.groupName) {
                    adjusted.groupId = group.id;
                }
            }
        }
    }
    if (filter.alsoInState > 0) {
        static const auto empty = std::make_shared<const QSet<int>>();
        const auto ids = m_alsoInSets.value(collectionIdAt(slot), empty);
        if (filter.alsoInState == 1) {
            adjusted.onlyIds = ids;
        } else {
            adjusted.excludeIds = ids;
        }
    }
    if (!filter.fullText.isEmpty()) {
        adjusted.onlyIds = intersectIds(adjusted.onlyIds, fullTextIds(slot, filter.fullText));
    }
    return adjusted;
}

std::shared_ptr<const QSet<int>> MainWindow::intersectIds(const std::shared_ptr<const QSet<int>> &a,
                                                          const std::shared_ptr<const QSet<int>> &b)
{
    if (!a) {
        return b;
    }
    if (!b) {
        return a;
    }
    auto result = std::make_shared<QSet<int>>(*a);
    result->intersect(*b);
    return result;
}

FullTextIndex *MainWindow::fullTextIndexFor(int slot) const
{
    const BookDatabase *database = databaseAt(slot);
    if (!database || !database->isOpen()) {
        return nullptr;
    }
    const QString path = database->databasePath();
    if (auto it = m_fullTextIndexes.constFind(path); it != m_fullTextIndexes.constEnd()) {
        return it->get();
    }
    // Searching never creates an index file; Tools → Full-text index does.
    if (!QFileInfo::exists(FullTextIndex::indexPathFor(path))) {
        return nullptr;
    }
    auto index = std::make_shared<FullTextIndex>();
    if (!index->open(path)) {
        return nullptr;
    }
    m_fullTextIndexes.insert(path, index);
    return index.get();
}

std::shared_ptr<const QSet<int>> MainWindow::fullTextIds(int slot, const QString &query) const
{
    static const auto none = std::make_shared<const QSet<int>>();
    FullTextIndex *index = fullTextIndexFor(slot);
    if (!index) {
        return none;  // no index for this collection: nothing matches
    }
    const QString key = index->indexPath() + QLatin1Char('\n') + query;
    if (auto it = m_fullTextCache.constFind(key); it != m_fullTextCache.constEnd()) {
        return *it;
    }
    QString error;
    auto ids = std::make_shared<const QSet<int>>(index->matchingBookIds(query, &error));
    if (!error.isEmpty()) {
        const_cast<MainWindow *>(this)->updateStatus(error);
    }
    m_fullTextCache.insert(key, ids);
    return ids;
}

QString MainWindow::fullTextHitsHtml(const BookRecord &book) const
{
    const QString query = m_fullTextEdit ? m_fullTextEdit->text().trimmed() : QString();
    FullTextIndex *index = query.isEmpty() ? nullptr : fullTextIndexFor(book.collection);
    if (!index) {
        return {};
    }
    QStringList keys{book.bookKey};
    if (!book.formats.isEmpty()) {
        if (const BookDatabase *database = databaseAt(book.collection)) {
            for (const BookRecord &file : database->formatSiblings(book.id)) {
                if (!keys.contains(file.bookKey)) {
                    keys << file.bookKey;
                }
            }
        }
    }
    QStringList lines;
    int total = 0;
    for (const QString &key : std::as_const(keys)) {
        const QList<FullTextHit> hits = index->searchInBook(key, query, 200);
        total += int(hits.size());
        for (const FullTextHit &hit : hits) {
            if (lines.size() >= 6) {
                break;
            }
            const QString where = hit.page > 0 ? tr2("fulltext.page").arg(hit.page) : hit.format.toUpper();
            lines << QStringLiteral("<i>%1</i>: %2").arg(where.toHtmlEscaped(), FullTextIndex::snippetToHtml(hit.snippet));
        }
    }
    if (total == 0) {
        return {};
    }
    QString html = lines.join(QStringLiteral("<br>"));
    if (total > lines.size()) {
        html += QStringLiteral("<br>") + tr2("fulltext.more").arg(total - lines.size());
    }
    return html;
}

void MainWindow::showFullTextDialog()
{
    if (!m_database.isOpen()) {
        return;
    }
    QString why;
    if (!FullTextIndex::isAvailable(&why)) {
        QMessageBox::warning(this, tr2("fulltext.title"), tr2("fulltext.unavailable").arg(why));
        return;
    }
    const QString id = m_settings.currentCollection();
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("fulltext.title"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(tr2("fulltext.hint").arg(m_settings.collectionName(id)), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    // Current state of the index.
    QString state = tr2("fulltext.no_index");
    if (QFileInfo::exists(FullTextIndex::indexPathFor(m_database.databasePath()))) {
        FullTextIndex index;
        if (index.open(m_database.databasePath())) {
            const FullTextCounts counts = index.counts();
            state = tr2("fulltext.state")
                        .arg(counts.withText)
                        .arg(counts.documents)
                        .arg(counts.noText)
                        .arg(QLocale().toString(counts.pages))
                        .arg(QLocale().formattedDataSize(counts.fileSize));
        }
    }
    layout->addWidget(new QLabel(state, &dialog));
    const QStringList chosen = m_settings.collectionValue(id, QStringLiteral("fulltextFormats"),
                                                          FullTextIndex::defaultFormats()).toStringList();
    QList<QCheckBox *> boxes;
    auto *formats = new QHBoxLayout;
    for (const QString &format : FullTextIndex::supportedFormats()) {
        auto *box = new QCheckBox(format.toUpper(), &dialog);
        box->setChecked(chosen.contains(format));
        box->setProperty("format", format);
        boxes << box;
        formats->addWidget(box);
    }
    formats->addStretch();
    layout->addLayout(formats);
    auto *note = new QLabel(tr2("fulltext.formats_note"), &dialog);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    QPushButton *start = buttons->addButton(tr2("fulltext.start"), QDialogButtonBox::AcceptRole);
    QPushButton *clear = buttons->addButton(tr2("fulltext.clear"), QDialogButtonBox::DestructiveRole);
    start->setDefault(true);
    start->setEnabled(!m_fullTextRunning);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(clear, &QPushButton::clicked, &dialog, [&]() {
        if (QMessageBox::question(&dialog, tr2("fulltext.title"), tr2("fulltext.clear_confirm")) != QMessageBox::Yes) {
            return;
        }
        m_fullTextIndexes.remove(m_database.databasePath());
        m_fullTextCache.clear();
        FullTextIndex index;
        if (index.open(m_database.databasePath())) {
            index.clear();
        }
        dialog.reject();
    });
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    QStringList selected;
    for (QCheckBox *box : std::as_const(boxes)) {
        if (box->isChecked()) {
            selected << box->property("format").toString();
        }
    }
    m_settings.setCollectionValue(id, QStringLiteral("fulltextFormats"), selected);
    startFullTextIndexing(m_database.databasePath(), selected, false);
}

void MainWindow::startFullTextIndexing(const QString &databasePath, const QStringList &formats, bool quiet)
{
    if (m_fullTextRunning || formats.isEmpty()) {
        return;
    }
    m_fullTextRunning = true;
    m_fullTextCancel = std::make_shared<std::atomic_bool>(false);
    const auto cancel = m_fullTextCancel;
    QPointer<QProgressDialog> progress;
    if (!quiet) {
        progress = new QProgressDialog(tr2("fulltext.running").arg(0).arg(0).arg(QString()), tr2("settings.cancel"), 0, 0, this);
        progress->setWindowTitle(tr2("fulltext.title"));
        progress->setWindowModality(Qt::NonModal);  // keep working while the index is built
        progress->setMinimumDuration(0);
        progress->setAttribute(Qt::WA_DeleteOnClose);
        connect(progress, &QProgressDialog::canceled, this, [cancel]() { cancel->store(true); });
        progress->show();
    }
    const QString name = QFileInfo(databasePath).completeBaseName();
    auto *watcher = new QFutureWatcher<FullTextStats>(this);
    connect(watcher, &QFutureWatcher<FullTextStats>::finished, this, [this, watcher, progress]() {
        const FullTextStats stats = watcher->result();
        watcher->deleteLater();
        m_fullTextRunning = false;
        if (progress) {
            progress->close();
        }
        m_fullTextCache.clear();
        if (!stats.error.isEmpty()) {
            updateStatus(stats.error);
        } else {
            updateStatus(tr2("fulltext.done").arg(stats.indexed).arg(stats.noText).arg(stats.unchanged)
                             .arg(stats.elapsedMs / 1000));
        }
        if (m_fullTextEdit && !m_fullTextEdit->text().trimmed().isEmpty()) {
            m_model->refresh();
        }
    });
    watcher->setFuture(QtConcurrent::run([this, databasePath, formats, cancel, progress, quiet, name,
                                          language = m_settings.language()]() {
        FullTextIndex index;
        QString error;
        if (!index.open(databasePath, &error)) {
            FullTextStats stats;
            stats.error = error;
            return stats;
        }
        FullTextIndex::Options options;
        options.formats = formats;
        return index.indexBooks(
            options,
            [this, progress, quiet, name, language](int done, int total, const QString &title) {
                QMetaObject::invokeMethod(this, [this, progress, quiet, name, language, done, total, title]() {
                    const QString text = Strings::text(QStringLiteral("fulltext.running"), language)
                                             .arg(done)
                                             .arg(total)
                                             .arg(title);
                    if (progress) {
                        progress->setMaximum(total);
                        progress->setValue(done);
                        progress->setLabelText(text);
                    } else if (quiet) {
                        updateStatus(name + QStringLiteral(": ") + text);
                    }
                });
            },
            cancel.get());
    }));
}

// ---- genre suggestions ---------------------------------------------------------------------------

QList<BookDetailsPanel::Suggestion> MainWindow::genreSuggestionsFor(const BookRecord &book) const
{
    QList<BookDetailsPanel::Suggestion> result;
    if (!m_insights || !book.genre.isEmpty()) {
        return result;
    }
    const AppLanguage language = m_settings.language();
    for (const auto &suggestion : m_insights->suggestGenres(collectionIdAt(book.collection), book)) {
        if (suggestion.confidence < 0.15) {
            continue;
        }
        result << BookDetailsPanel::Suggestion{
            suggestion.code, GenreCatalog::displayName(suggestion.code, language),
            QStringLiteral("%1 %2%").arg(genreReasonText(suggestion.reasons, language)).arg(qRound(suggestion.confidence * 100))};
    }
    return result;
}

void MainWindow::applyGenreToBook(const BookRecord &book, const QString &code)
{
    BookDatabase *database = databaseAt(book.collection);
    if (!database || code.isEmpty()) {
        return;
    }
    BookEdit edit;
    edit.genres = QStringList{code};
    QString error;
    if (!database->editBooks({book.id}, edit, &error)) {
        QMessageBox::warning(this, tr2("app.title"), error);
        return;
    }
    m_model->reloadRows();
    onCurrentBookChanged();
    scheduleInsightsRebuild();
}

void MainWindow::suggestGenresForSelected()
{
    if (!m_insights) {
        updateStatus(tr2("suggest.not_ready"));
        scheduleInsightsRebuild();
        return;
    }
    QList<BookRecord> books;
    for (const BookRecord &book : selectedBooks()) {
        if (book.genre.isEmpty()) {
            books << book;
        }
    }
    if (books.isEmpty()) {
        QMessageBox::information(this, tr2("app.title"), tr2("suggest.none_without_genre"));
        return;
    }
    const int limit = 3000;
    if (books.size() > limit) {
        books = books.mid(0, limit);
    }
    const AppLanguage language = m_settings.language();

    QDialog dialog(this);
    dialog.setWindowTitle(tr2("suggest.title"));
    dialog.resize(980, 600);
    auto *layout = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(tr2("suggest.hint"), &dialog);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *table = new QTableWidget(int(books.size()), 4, &dialog);
    table->setHorizontalHeaderLabels({tr2("table.title"), tr2("table.author"), tr2("suggest.genre"), tr2("suggest.why")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table->verticalHeader()->setVisible(false);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    QList<QComboBox *> combos;
    int withSuggestion = 0;
    for (int row = 0; row < books.size(); ++row) {
        const BookRecord &book = books.at(row);
        auto *title = new QTableWidgetItem(book.title);
        title->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        table->setItem(row, 0, title);
        table->setItem(row, 1, new QTableWidgetItem(book.author));
        auto *combo = new QComboBox(table);
        combo->addItem(tr2("suggest.skip"), QString());
        const auto suggestions = m_insights->suggestGenres(collectionIdAt(book.collection), book);
        QStringList why;
        for (const auto &suggestion : suggestions) {
            combo->addItem(QStringLiteral("%1 (%2%)").arg(GenreCatalog::displayName(suggestion.code, language))
                               .arg(qRound(suggestion.confidence * 100)),
                           suggestion.code);
            why << genreReasonText(suggestion.reasons, language);
        }
        const bool confident = !suggestions.isEmpty() && suggestions.first().confidence >= 0.35;
        combo->setCurrentIndex(suggestions.isEmpty() ? 0 : 1);
        title->setCheckState(confident ? Qt::Checked : Qt::Unchecked);
        withSuggestion += suggestions.isEmpty() ? 0 : 1;
        table->setCellWidget(row, 2, combo);
        table->setItem(row, 3, new QTableWidgetItem(why.value(0)));
        connect(combo, &QComboBox::currentIndexChanged, table, [table, row, why, combo](int index) {
            table->item(row, 3)->setText(index > 0 ? why.value(index - 1) : QString());
            table->item(row, 0)->setCheckState(combo->currentData().toString().isEmpty() ? Qt::Unchecked : Qt::Checked);
        });
        combos << combo;
    }
    layout->addWidget(table, 1);
    layout->addWidget(new QLabel(tr2("suggest.summary").arg(books.size()).arg(withSuggestion), &dialog));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    QPushButton *apply = buttons->addButton(tr2("suggest.apply"), QDialogButtonBox::AcceptRole);
    apply->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    // One edit per (collection, genre).
    QHash<int, QHash<QString, QVector<int>>> edits;
    int applied = 0;
    for (int row = 0; row < books.size(); ++row) {
        const QString code = combos.at(row)->currentData().toString();
        if (code.isEmpty() || table->item(row, 0)->checkState() != Qt::Checked) {
            continue;
        }
        edits[books.at(row).collection][code] << books.at(row).id;
        ++applied;
    }
    QString error;
    for (auto slot = edits.cbegin(); slot != edits.cend(); ++slot) {
        BookDatabase *database = databaseAt(slot.key());
        for (auto genre = slot->cbegin(); database && genre != slot->cend(); ++genre) {
            BookEdit edit;
            edit.genres = QStringList{genre.key()};
            if (!database->editBooks(genre.value(), edit, &error)) {
                QMessageBox::warning(this, tr2("app.title"), error);
                break;
            }
        }
    }
    if (applied > 0) {
        m_model->reloadRows();
        populateGenreCombo();
        populateLanguageCombo();
        onCurrentBookChanged();
        scheduleInsightsRebuild();
        updateStatus(tr2("suggest.applied").arg(applied));
    }
}

// ---- reading history -----------------------------------------------------------------------------

void MainWindow::recordOpened(const BookRecord &book)
{
    BookDatabase *database = databaseAt(book.collection);
    if (!database || book.bookKey.isEmpty()) {
        return;
    }
    QString error;
    // Another format of a multi-format book: the history belongs to the book's listed row.
    QString key = book.bookKey;
    if (book.formatOf > 0) {
        const QHash<int, BookRecord> primary = database->loadBooksByIds({book.formatOf}, &error);
        if (primary.contains(book.formatOf)) {
            key = primary.value(book.formatOf).bookKey;
        }
    }
    database->markOpened({key}, &error);
    m_model->reloadRows();
    if (m_readCombo->currentData().toInt() == 3) {
        m_model->refresh();
    }
    // A book without a genre: offer one (the details panel shows clickable suggestions).
    BookRecord current = book;
    if (current.genre.isEmpty()) {
        const auto suggestions = genreSuggestionsFor(current);
        if (!suggestions.isEmpty()) {
            updateStatus(tr2("suggest.on_open").arg(suggestions.first().name));
        }
    }
    onCurrentBookChanged();
}

void MainWindow::clearHistoryOfSelected()
{
    const QHash<int, QStringList> keys = selectedKeysBySlot();
    QString error;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        if (BookDatabase *database = databaseAt(it.key())) {
            database->clearOpened(it.value(), &error);
        }
    }
    userDataChanged();
    onCurrentBookChanged();
}

// ---- columns ---------------------------------------------------------------------------------------

namespace {
// Shown in the book's details instead of the table (still used for sorting, e.g. the reading history).
bool detailsOnlyColumn(int column)
{
    return column == BookDatabase::LocationColumn || column == BookDatabase::OpenedColumn;
}
} // namespace

void MainWindow::applyColumnVisibility()
{
    for (int column = BookDatabase::TitleColumn; column < BookDatabase::ColumnCount; ++column) {
        m_tableView->setColumnHidden(column, detailsOnlyColumn(column) || m_autoHiddenColumns.contains(column)
                                                 || m_userHiddenColumns.contains(column));
    }
}

void MainWindow::showHeaderMenu(const QPoint &position)
{
    QMenu menu(this);
    for (int column = BookDatabase::AuthorColumn; column < BookDatabase::ColumnCount; ++column) {
        if (detailsOnlyColumn(column)) {
            continue;
        }
        QAction *action = menu.addAction(m_model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString());
        action->setCheckable(true);
        action->setChecked(!m_userHiddenColumns.contains(column));
        if (m_autoHiddenColumns.contains(column)) {
            action->setEnabled(false);
            action->setToolTip(tr2("columns.not_applicable"));
        }
        connect(action, &QAction::toggled, this, [this, column](bool shown) {
            if (shown) {
                m_userHiddenColumns.remove(column);
            } else {
                m_userHiddenColumns.insert(column);
            }
            QVariantList hidden;
            for (const int value : std::as_const(m_userHiddenColumns)) {
                hidden << value;
            }
            m_settings.setUiValue(QStringLiteral("hiddenColumns"), hidden);
            applyColumnVisibility();
        });
    }
    menu.exec(m_tableView->horizontalHeader()->mapToGlobal(position));
}

// ---- watching library folders --------------------------------------------------------------------

bool MainWindow::watchEnabled(const QString &collectionId) const
{
    return m_settings.collectionValue(collectionId, QStringLiteral("watchFolder"), true).toBool();
}

void MainWindow::setupFolderWatching()
{
    if (!m_folderWatcher) {
        m_folderWatcher = new QFileSystemWatcher(this);
        connect(m_folderWatcher, &QFileSystemWatcher::directoryChanged, this, &MainWindow::onWatchedFolderChanged);
        m_watchTimer = new QTimer(this);
        m_watchTimer->setSingleShot(true);
        m_watchTimer->setInterval(kWatchDelayMs);
        connect(m_watchTimer, &QTimer::timeout, this, &MainWindow::runWatchedUpdates);
    }
    const QStringList watched = m_folderWatcher->directories();
    if (!watched.isEmpty()) {
        m_folderWatcher->removePaths(watched);
    }
    m_watchedRoots.clear();
    int budget = kMaxWatchedFolders;
    for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
        const QString id = collectionIdAt(slot);
        const BookDatabase *database = databaseAt(slot);
        if (id.isEmpty() || !database || !database->isOpen() || !watchEnabled(id)) {
            continue;
        }
        const QString root = database->databaseSetting(QStringLiteral("absoluteLibraryPath"));
        if (root.isEmpty() || !QFileInfo(root).isDir()) {
            continue;
        }
        const QString canonical = ArchiveScanner::canonicalDirectory(root);
        m_watchedRoots.insert(canonical, id);
        QStringList folders{canonical};
        QDirIterator it(canonical, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (it.hasNext() && folders.size() < budget) {
            folders << it.next();
        }
        budget -= int(folders.size());
        m_folderWatcher->addPaths(folders);
        if (budget <= 0) {
            break;
        }
    }
}

void MainWindow::onWatchedFolderChanged(const QString &path)
{
    for (auto it = m_watchedRoots.cbegin(); it != m_watchedRoots.cend(); ++it) {
        if (path == it.key() || path.startsWith(it.key() + QLatin1Char('/'))) {
            m_watchDirty.insert(it.value());
            // A new sub-folder must be watched too.
            if (QFileInfo(path).isDir()) {
                QDirIterator dirs(path, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
                QStringList added;
                while (dirs.hasNext()) {
                    const QString folder = dirs.next();
                    if (!m_folderWatcher->directories().contains(folder)) {
                        added << folder;
                    }
                }
                if (!added.isEmpty()) {
                    m_folderWatcher->addPaths(added);
                }
            }
        }
    }
    if (!m_watchDirty.isEmpty()) {
        m_watchTimer->start();
    }
}

void MainWindow::runWatchedUpdates()
{
    // Not while the user is in a dialog, a scan runs or a query is loading: try again later.
    if (m_backgroundUpdater || QApplication::activeModalWidget() || m_queryRunning) {
        m_watchTimer->start();
        return;
    }
    while (!m_watchDirty.isEmpty()) {
        const QString id = *m_watchDirty.cbegin();
        m_watchDirty.remove(id);
        if (startBackgroundUpdate(id, false)) {
            return;  // the next one runs when this finishes
        }
    }
}

void MainWindow::scheduleWatchedUpdate(const QString &collectionId)
{
    m_watchDirty.insert(collectionId);
    if (m_watchTimer) {
        m_watchTimer->start();
    }
}

bool MainWindow::startBackgroundUpdate(const QString &collectionId, bool reportNothing)
{
    const int slot = slotOfCollection(collectionId);
    BookDatabase *shown = databaseAt(slot);
    if (slot < 0 || !shown || !shown->isOpen()) {
        return false;
    }
    const QString root = shown->databaseSetting(QStringLiteral("absoluteLibraryPath"));
    if (root.isEmpty() || !QFileInfo(root).isDir()) {
        return false;
    }
    const QString canonical = ArchiveScanner::canonicalDirectory(root);
    // A separate connection writes the scan, so the table and the user's ratings keep working.
    auto database = std::make_unique<BookDatabase>();
    QString error;
    if (!database->open(shown->databasePath(), &error)) {
        return false;
    }
    const int knownCount = int(database->knownFiles(canonical).size());
    const IncrementalScanPlan plan = LibraryUpdater::plan(*database, canonical);
    LibraryUpdater::Job job;
    job.libraryPath = canonical;
    // Files still being copied (changed in the last seconds) wait for the next round.
    const QDateTime settled = QDateTime::currentDateTime().addSecs(-5);
    bool waiting = false;
    for (const QString &file : plan.newFiles + plan.changedFiles) {
        if (QFileInfo(file).lastModified() > settled) {
            waiting = true;
        } else {
            job.files << file;
        }
    }
    // Removing is safe only for a few files (a missing drive would look like "everything gone").
    if (!plan.missingFiles.isEmpty() && plan.missingFiles.size() <= qMax(20, knownCount / 10)) {
        job.removedRelativePaths = plan.missingFiles;
    }
    if (waiting) {
        scheduleWatchedUpdate(collectionId);
    }
    if (job.files.isEmpty() && job.removedRelativePaths.isEmpty()) {
        if (reportNothing) {
            updateStatus(tr2("message.update_nothing"));
        }
        return false;
    }
    job.threadCount = qBound(1, QThread::idealThreadCount() / 2, 4);
    auto updater = std::make_unique<LibraryUpdater>(database.get());
    const QString name = m_settings.collectionName(collectionId);
    connect(updater.get(), &LibraryUpdater::progress, this, [this, name](int done, int total) {
        updateStatus(tr2("watch.progress").arg(name).arg(done).arg(total));
    });
    connect(updater.get(), &LibraryUpdater::finished, this, [this, name, collectionId](const LibraryUpdater::Summary &summary) {
        // Deleting the updater inside its own signal is unsafe: do it on the next turn.
        QTimer::singleShot(0, this, [this, name, summary, collectionId]() {
            m_backgroundUpdater.reset();
            m_backgroundDatabase.reset();
            if (!summary.error.isEmpty()) {
                updateStatus(summary.error);
            } else {
                updateStatus(tr2("watch.done").arg(name).arg(summary.books).arg(summary.removed));
            }
            m_model->refresh();
            populateGenreCombo();
            populateLanguageCombo();
            populateFolderCombo();
            scheduleInsightsRebuild();
            // A collection with a full-text index keeps it current.
            const int slot = slotOfCollection(collectionId);
            if (const BookDatabase *database = databaseAt(slot);
                database && QFileInfo::exists(FullTextIndex::indexPathFor(database->databasePath()))) {
                startFullTextIndexing(database->databasePath(),
                                      m_settings.collectionValue(collectionId, QStringLiteral("fulltextFormats"),
                                                                 FullTextIndex::defaultFormats()).toStringList(),
                                      true);
            }
            if (!m_watchDirty.isEmpty()) {
                m_watchTimer->start();
            }
        });
    });
    if (!updater->start(job, &error)) {
        updateStatus(error);
        return false;
    }
    updateStatus(tr2("watch.started").arg(name).arg(job.files.size()));
    m_backgroundDatabase = std::move(database);
    m_backgroundUpdater = std::move(updater);
    return true;
}

// ---- identical files -----------------------------------------------------------------------------

void MainWindow::findIdenticalFiles()
{
    struct File {
        int slot = 0;
        int id = 0;
        QString path;        // absolute archive/file path
        QString entry;       // archive member ("" = plain file)
        QString format;
        qint64 size = 0;
        QByteArray hash;
    };
    // Every open collection's rows, grouped by format + size; only groups with a plain file
    // are hashed (archive members of the same size are read only when a loose file matches).
    QList<QPair<int, QString>> databases;
    for (int slot = 0; slot < m_model->sourceCount(); ++slot) {
        if (const BookDatabase *database = databaseAt(slot); database && database->isOpen()) {
            databases << qMakePair(slot, database->databasePath());
        }
    }
    if (databases.isEmpty()) {
        return;
    }
    QList<QList<File>> groups;
    bool canceled = false;
    runBusy(this, tr2("identical.title"), tr2("identical.searching"), [&]() {
        QHash<QString, QList<File>> bySize;
        QList<QPair<int, QString>> roots;  // per source: library folder
        // 1. Loose files of every collection (their real size on disk).
        QSet<qint64> sizes;
        const auto forEachRow = [&](const QString &path, const QString &sql,
                                    const std::function<void(const QString &root, const QSqlQuery &)> &row) {
            const QString connection = QStringLiteral("identical-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
            {
                QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
                db.setDatabaseName(path);
                db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
                if (db.open()) {
                    QString root;
                    QSqlQuery setting(db);
                    if (setting.exec(QStringLiteral("SELECT value FROM settings WHERE key = 'absoluteLibraryPath'"))
                        && setting.next()) {
                        root = QDir::cleanPath(setting.value(0).toString());
                    }
                    QSqlQuery query(db);
                    query.setForwardOnly(true);
                    if (query.exec(sql)) {
                        while (query.next()) {
                            row(root, query);
                        }
                    }
                }
            }
            QSqlDatabase::removeDatabase(connection);
        };
        const auto absolute = [](const QString &root, const QString &stored) {
            return root.isEmpty() || QFileInfo(stored).isAbsolute() ? stored : root + QLatin1Char('/') + stored;
        };
        for (const auto &source : std::as_const(databases)) {
            forEachRow(source.second,
                       QStringLiteral("SELECT id, archive_path, format FROM books WHERE entry_path IS NULL OR entry_path = ''"),
                       [&](const QString &root, const QSqlQuery &query) {
                           File file{source.first, query.value(0).toInt(), absolute(root, query.value(1).toString()),
                                     QString(), query.value(2).toString(), 0, {}};
                           file.size = QFileInfo(file.path).size();
                           if (file.size > 0) {
                               sizes.insert(file.size);
                               bySize[file.format + QLatin1Char('|') + QString::number(file.size)] << file;
                           }
                       });
        }
        // 2. Archive members with the size of some loose file.
        for (const auto &source : std::as_const(databases)) {
            forEachRow(source.second,
                       QStringLiteral("SELECT id, book_size, format, archive_path, entry_path FROM books "
                                      "WHERE entry_path IS NOT NULL AND entry_path <> '' AND book_size > 0"),
                       [&](const QString &root, const QSqlQuery &query) {
                           const qint64 size = query.value(1).toLongLong();
                           if (!sizes.contains(size)) {
                               return;
                           }
                           File file{source.first, query.value(0).toInt(), absolute(root, query.value(3).toString()),
                                     query.value(4).toString(), query.value(2).toString(), size, {}};
                           const QString key = file.format + QLatin1Char('|') + QString::number(size);
                           if (bySize.contains(key)) {
                               bySize[key] << file;
                           }
                       });
        }
        for (auto it = bySize.begin(); it != bySize.end(); ++it) {
            QList<File> &files = it.value();
            if (files.size() < 2) {
                continue;
            }
            QHash<QByteArray, QList<File>> byHash;
            for (File &file : files) {
                QCryptographicHash hash(QCryptographicHash::Sha1);
                if (file.entry.isEmpty()) {
                    QFile input(file.path);
                    if (!input.open(QIODevice::ReadOnly)) {
                        continue;
                    }
                    hash.addData(&input);
                } else {
                    QString error;
                    hash.addData(ZipReader::readEntryChain(file.path, file.entry.split(QChar(0x1f)), &error));
                }
                file.hash = hash.result();
                byHash[file.hash] << file;
            }
            for (const QList<File> &same : std::as_const(byHash)) {
                if (same.size() > 1) {
                    groups << same;
                }
            }
        }
    });
    if (canceled) {
        return;
    }
    if (groups.isEmpty()) {
        QMessageBox::information(this, tr2("identical.title"), tr2("identical.none"));
        return;
    }
    std::sort(groups.begin(), groups.end(), [](const QList<File> &a, const QList<File> &b) {
        return a.first().size * (a.size() - 1) > b.first().size * (b.size() - 1);
    });
    qint64 wasted = 0;
    for (const auto &group : std::as_const(groups)) {
        wasted += group.first().size * (group.size() - 1);
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr2("identical.title"));
    dialog.resize(1000, 620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *summary = new QLabel(tr2("identical.summary").arg(groups.size()).arg(QLocale().formattedDataSize(wasted)), &dialog);
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto *tree = new QTreeWidget(&dialog);
    tree->setHeaderLabels({tr2("identical.file"), tr2("table.collection")});
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setStretchLastSection(false);
    for (const QList<File> &group : std::as_const(groups)) {
        auto *top = new QTreeWidgetItem(tree, {tr2("identical.group").arg(group.size()).arg(
                                                   QLocale().formattedDataSize(group.first().size)),
                                               QString()});
        top->setFirstColumnSpanned(true);
        bool keptOne = false;
        // Keep a copy in the active collection when there is one: check every other loose file.
        int keepIndex = 0;
        for (int i = 0; i < group.size(); ++i) {
            if (group.at(i).slot == 0) {
                keepIndex = i;
                break;
            }
        }
        for (int i = 0; i < group.size(); ++i) {
            const File &file = group.at(i);
            const QString display = file.entry.isEmpty()
                ? QDir::toNativeSeparators(file.path)
                : QDir::toNativeSeparators(file.path) + QStringLiteral(" › ") + ArchiveScanner::displayEntryPath(file.entry);
            auto *item = new QTreeWidgetItem(top, {display, m_model->sourceName(file.slot)});
            item->setData(0, Qt::UserRole, file.entry.isEmpty() ? file.path : QString());
            item->setData(1, Qt::UserRole, collectionIdAt(file.slot));
            if (file.entry.isEmpty()) {
                item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
                const bool remove = i != keepIndex && (keptOne || i > keepIndex || group.at(keepIndex).entry.isEmpty());
                item->setCheckState(0, remove ? Qt::Checked : Qt::Unchecked);
                keptOne = keptOne || !remove;
            } else {
                item->setToolTip(0, tr2("identical.in_archive"));
            }
        }
        top->setExpanded(true);
    }
    layout->addWidget(tree, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QPushButton *showButton = buttons->addButton(tr2("menu.show_in_folder"), QDialogButtonBox::ActionRole);
    QPushButton *trashButton = buttons->addButton(tr2("identical.trash"), QDialogButtonBox::DestructiveRole);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(showButton, &QPushButton::clicked, &dialog, [tree]() {
        const QTreeWidgetItem *item = tree->currentItem();
        const QString path = item ? item->data(0, Qt::UserRole).toString() : QString();
        if (!path.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
        }
    });
    connect(trashButton, &QPushButton::clicked, &dialog, [&]() {
        QList<QTreeWidgetItem *> checked;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem *top = tree->topLevelItem(i);
            int remaining = 0;
            QList<QTreeWidgetItem *> marked;
            for (int j = 0; j < top->childCount(); ++j) {
                QTreeWidgetItem *child = top->child(j);
                if (child->checkState(0) == Qt::Checked && !child->isDisabled()) {
                    marked << child;
                } else if (!child->isDisabled()) {
                    ++remaining;
                }
            }
            // Never every copy of a file.
            if (remaining == 0 && !marked.isEmpty()) {
                marked.removeLast();
            }
            checked << marked;
        }
        if (checked.isEmpty()) {
            return;
        }
        if (QMessageBox::question(&dialog, tr2("identical.title"), tr2("identical.trash_confirm").arg(checked.size()))
            != QMessageBox::Yes) {
            return;
        }
        int moved = 0;
        QStringList failed;
        for (QTreeWidgetItem *item : std::as_const(checked)) {
            const QString path = item->data(0, Qt::UserRole).toString();
            if (QFile::moveToTrash(path)) {
                ++moved;
                item->setDisabled(true);
                item->setCheckState(0, Qt::Unchecked);
                item->setText(0, item->text(0) + QStringLiteral("  — ") + tr2("identical.trashed"));
                scheduleWatchedUpdate(item->data(1, Qt::UserRole).toString());
            } else {
                failed << path;
            }
        }
        summary->setText(tr2("identical.trashed_count").arg(moved)
                         + (failed.isEmpty() ? QString() : QStringLiteral("\n") + failed.join(QLatin1Char('\n'))));
    });
    dialog.exec();
}
