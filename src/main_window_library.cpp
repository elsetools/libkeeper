// Library features of the main window: details panel, user data (ratings, read marks,
// groups), metadata corrections, extra filters and presets, statistics, backups.
// Collections (several libraries shown together) are in main_window_collections.cpp.
#include "main_window.h"

#include "archive_scanner.h"
#include "book_details_panel.h"
#include "book_edit_dialog.h"
#include "book_files.h"
#include "book_table_model.h"
#include "genre_catalog.h"
#include "inpx_catalog.h"
#include "text_catalog.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDate>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSplitter>
#include <QTableView>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

QString MainWindow::tr2(const char *key) const
{
    return Strings::text(QString::fromLatin1(key), m_settings.language());
}

// ---- construction ------------------------------------------------------------------------------

void MainWindow::buildLibraryUi(QWidget *central, QVBoxLayout *rootLayout, QHBoxLayout *buttonLayout,
                                QHBoxLayout *yearsLayout)
{
    // Active collection, the collections menu and "search everything" sit in the button row.
    m_collectionLabel = new QLabel(central);
    m_collectionCombo = new QComboBox(central);
    m_collectionCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_collectionsButton = new QPushButton(central);
    m_collectionsMenu = new QMenu(m_collectionsButton);
    m_collectionsButton->setMenu(m_collectionsMenu);
    connect(m_collectionsMenu, &QMenu::aboutToShow, this, &MainWindow::populateCollectionsMenu);
    m_anyTextEdit = new QLineEdit(central);
    m_anyTextEdit->setClearButtonEnabled(true);
    m_anyTextEdit->setMinimumWidth(320);
    buttonLayout->addWidget(m_anyTextEdit, 2);
    // The active collection is chosen from the Collections menu; the combo only keeps the list.
    m_collectionLabel->hide();
    m_collectionCombo->hide();
    // Collections come first: create/open/update a collection's database, its settings, which are shown.
    buttonLayout->insertWidget(0, m_collectionsButton);
    auto *updateShortcut = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(updateShortcut, &QShortcut::activated, this, [this]() {
        if (m_database.isOpen()) {
            updateDatabase();
        }
    });
    // Shown while an e-reader or phone is connected.
    m_devicesButton = new QPushButton(central);
    buttonLayout->insertWidget(buttonLayout->indexOf(m_settingsButton) + 1, m_devicesButton);

    m_moreFiltersButton = new QToolButton(central);
    m_moreFiltersButton->setCheckable(true);
    m_moreFiltersButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_moreFiltersButton->setArrowType(Qt::DownArrow);
    yearsLayout->insertWidget(yearsLayout->count() - 1, m_moreFiltersButton);

    m_presetCombo = new QComboBox(central);
    m_presetCombo->setMinimumContentsLength(16);
    m_presetCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_savePresetButton = new QPushButton(central);
    m_deletePresetButton = new QPushButton(central);
    yearsLayout->addWidget(m_presetCombo);
    yearsLayout->addWidget(m_savePresetButton);
    yearsLayout->addWidget(m_deletePresetButton);

    m_moreFiltersWidget = new QWidget(central);
    // Two rows: text fields (annotation, keywords, text inside books), then the choices.
    auto *moreRows = new QVBoxLayout(m_moreFiltersWidget);
    moreRows->setContentsMargins(0, 0, 0, 0);
    auto *moreText = new QHBoxLayout;
    auto *more = new QHBoxLayout;
    moreRows->addLayout(moreText);
    moreRows->addLayout(more);
    m_annotationEdit = new QLineEdit(m_moreFiltersWidget);
    m_keywordsEdit = new QLineEdit(m_moreFiltersWidget);
    m_formatCombo = new QComboBox(m_moreFiltersWidget);
    m_addedSinceCombo = new QComboBox(m_moreFiltersWidget);
    m_libRateCombo = new QComboBox(m_moreFiltersWidget);
    m_myRatingCombo = new QComboBox(m_moreFiltersWidget);
    // Read / unread / opened in the app: always shown, next to "hide duplicates".
    m_readCombo = new QComboBox(central);
    yearsLayout->insertWidget(yearsLayout->indexOf(m_moreFiltersButton), m_readCombo);
    m_groupCombo = new QComboBox(m_moreFiltersWidget);
    m_folderCombo = new QComboBox(m_moreFiltersWidget);
    m_alsoInCombo = new QComboBox(m_moreFiltersWidget);
    m_fullTextEdit = new QLineEdit(m_moreFiltersWidget);
    m_fullTextEdit->setClearButtonEnabled(true);
    m_folderCombo->setMinimumContentsLength(14);
    m_folderCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    for (QLineEdit *edit : {m_annotationEdit, m_keywordsEdit}) {
        edit->setClearButtonEnabled(true);
        moreText->addWidget(edit, 2);
    }
    moreText->addWidget(m_fullTextEdit, 3);
    for (QComboBox *combo : {m_formatCombo, m_addedSinceCombo, m_libRateCombo, m_myRatingCombo, m_groupCombo,
                             m_folderCombo, m_alsoInCombo}) {
        more->addWidget(combo);
    }
    more->addStretch();
    m_moreFiltersWidget->setVisible(false);
    rootLayout->addWidget(m_moreFiltersWidget);

    // Table | details panel.
    m_splitter = new QSplitter(Qt::Horizontal, central);
    m_detailsPanel = new BookDetailsPanel(m_settings, m_splitter);
    m_splitter->addWidget(m_tableView);
    m_splitter->addWidget(m_detailsPanel);
    m_splitter->setStretchFactor(0, 4);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setChildrenCollapsible(true);
    rootLayout->addWidget(m_splitter, 1);

    // Tools menu additions.
    const auto addAction = [this](QMenu *menu, const char *key, auto slot) {
        QAction *action = menu->addAction(QString(), this, slot);
        m_translatedActions << qMakePair(action, QString::fromLatin1(key));
        return action;
    };
    m_toolsMenu->addSeparator();
    addAction(m_toolsMenu, "tools.import_files", &MainWindow::importFiles);
    addAction(m_toolsMenu, "suggest.menu", &MainWindow::suggestGenresForSelected);
    addAction(m_toolsMenu, "identical.menu", &MainWindow::findIdenticalFiles);
    addAction(m_toolsMenu, "fulltext.menu", &MainWindow::showFullTextDialog);
    addAction(m_toolsMenu, "kindle.settings_menu", &MainWindow::editKindleSettings);
    addAction(m_toolsMenu, "tools.sync_inpx", &MainWindow::syncInpxNow);
    addAction(m_toolsMenu, "tools.relocate", &MainWindow::relocateLibrary);
    m_toolsMenu->addSeparator();
    addAction(m_toolsMenu, "tools.rename_author", &MainWindow::renameAuthor);
    addAction(m_toolsMenu, "tools.rename_series", &MainWindow::renameSeries);
    addAction(m_toolsMenu, "tools.groups", &MainWindow::manageGroups);
    m_toolsMenu->addSeparator();
    addAction(m_toolsMenu, "tools.statistics", &MainWindow::showStatistics);
    addAction(m_toolsMenu, "tools.export_list", &MainWindow::exportBookList);
    {
        QAction *catalog = m_toolsMenu->addAction(QString(), this, [this]() { createCatalog(); });
        m_translatedActions << qMakePair(catalog, QStringLiteral("catalog.menu"));
    }
    addAction(m_toolsMenu, "tools.export_userdata", &MainWindow::exportUserData);
    addAction(m_toolsMenu, "tools.import_userdata", &MainWindow::importUserData);

    // Signals.
    connect(m_anyTextEdit, &QLineEdit::textChanged, m_filterTimer, qOverload<>(&QTimer::start));
    for (QLineEdit *edit : {m_annotationEdit, m_keywordsEdit}) {
        // Unindexed (full scan): only on Enter / focus loss.
        connect(edit, &QLineEdit::editingFinished, this, &MainWindow::applyFilters);
    }
    connect(m_anyTextEdit, &QLineEdit::returnPressed, this, [this]() {
        m_filterTimer->stop();
        applyFilters();
    });
    for (QComboBox *combo : {m_formatCombo, m_addedSinceCombo, m_libRateCombo, m_myRatingCombo, m_readCombo, m_groupCombo,
                             m_folderCombo, m_alsoInCombo}) {
        connect(combo, &QComboBox::activated, this, &MainWindow::applyFilters);
    }
    // Reading history: most recently opened first (the date is in the book's details).
    connect(m_readCombo, &QComboBox::activated, this, [this]() {
        if (m_readCombo->currentData().toInt() == 3) {
            m_tableView->sortByColumn(BookDatabase::OpenedColumn, Qt::DescendingOrder);
        }
    });
    connect(m_fullTextEdit, &QLineEdit::returnPressed, this, &MainWindow::applyFilters);
    connect(m_fullTextEdit, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (text.isEmpty()) {
            applyFilters();  // the clear button
        }
    });
    connect(m_moreFiltersButton, &QToolButton::toggled, this, [this](bool on) {
        m_moreFiltersWidget->setVisible(on);
        m_moreFiltersButton->setArrowType(on ? Qt::UpArrow : Qt::DownArrow);
    });
    connect(m_presetCombo, &QComboBox::activated, this, &MainWindow::applyPreset);
    connect(m_savePresetButton, &QPushButton::clicked, this, &MainWindow::savePreset);
    connect(m_deletePresetButton, &QPushButton::clicked, this, &MainWindow::deletePreset);
    connect(m_collectionCombo, &QComboBox::activated, this, &MainWindow::switchCollection);
    setAcceptDrops(true);  // drop files on the window = import them into the active collection

    m_tableView->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tableView, &QTableView::customContextMenuRequested, this, &MainWindow::showTableContextMenu);
    connect(m_tableView->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            &MainWindow::onCurrentBookChanged);
    connect(m_model, &QAbstractItemModel::modelReset, this, &MainWindow::onCurrentBookChanged);
    connect(m_detailsPanel, &BookDetailsPanel::userDataChanged, this, &MainWindow::userDataChanged);
    connect(m_detailsPanel, &BookDetailsPanel::openRequested, this, &MainWindow::openCurrentBook);
    connect(m_detailsPanel, &BookDetailsPanel::editRequested, this, &MainWindow::editSelectedBooks);
    connect(m_detailsPanel, &BookDetailsPanel::openFormatRequested, this, &MainWindow::openBook);
    connect(m_detailsPanel, &BookDetailsPanel::applyGenreRequested, this, [this](const QString &code) {
        const QList<BookRecord> books = selectedBooks();
        if (!books.isEmpty()) {
            applyGenreToBook(books.first(), code);
        }
    });

    auto *openShortcut = new QShortcut(QKeySequence(Qt::Key_Return), m_tableView);
    openShortcut->setContext(Qt::WidgetShortcut);
    connect(openShortcut, &QShortcut::activated, this, &MainWindow::openCurrentBook);
    auto *editShortcut = new QShortcut(QKeySequence(Qt::Key_F2), m_tableView);
    editShortcut->setContext(Qt::WidgetShortcut);
    connect(editShortcut, &QShortcut::activated, this, &MainWindow::editSelectedBooks);
    for (int rating = 0; rating <= 5; ++rating) {
        auto *shortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key(Qt::Key_0 + rating)), m_tableView);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this, rating]() { setRatingOfSelected(rating); });
    }

    BookFiles::clearReadingFolder();  // books extracted for reading in the previous session
    setupDeviceWatching();
    populateCollections();
}

void MainWindow::retranslateLibraryUi()
{
    if (m_devicesMenu) {
        updateDevicesButton();
    }
    m_anyTextEdit->setPlaceholderText(tr2("search.any"));
    m_anyTextEdit->setToolTip(tr2("search.any_tooltip"));
    m_collectionLabel->setText(tr2("collection.label"));
    updateCollectionsButton();
    m_collectionsButton->setToolTip(tr2("collection.menu_tooltip"));
    m_folderCombo->setToolTip(tr2("filter.folder_tooltip"));
    m_moreFiltersButton->setText(tr2("filter.more"));
    m_annotationEdit->setPlaceholderText(tr2("filter.annotation"));
    m_keywordsEdit->setPlaceholderText(tr2("filter.keywords"));
    m_annotationEdit->setToolTip(tr2("filter.slow_tooltip"));
    m_keywordsEdit->setToolTip(tr2("filter.slow_tooltip"));
    m_savePresetButton->setText(tr2("filter.preset_save"));
    m_deletePresetButton->setText(tr2("filter.preset_delete"));
    for (const auto &[action, key] : std::as_const(m_translatedActions)) {
        action->setText(Strings::text(key, m_settings.language()));
    }

    const auto fill = [](QComboBox *combo, const QList<QPair<QString, QVariant>> &items) {
        const int index = qMax(0, combo->currentIndex());
        const QSignalBlocker blocker(combo);
        combo->clear();
        for (const auto &[label, value] : items) {
            combo->addItem(label, value);
        }
        combo->setCurrentIndex(qMin(index, combo->count() - 1));
    };
    {
        QList<QPair<QString, QVariant>> formats{{tr2("filter.format_any"), QString()}};
        for (const char *format : {"fb2", "epub", "pdf", "djvu", "mobi", "azw3", "docx", "doc", "rtf", "chm"}) {
            formats << qMakePair(QString::fromLatin1(format).toUpper(), QVariant(QString::fromLatin1(format)));
        }
        fill(m_formatCombo, formats);
    }
    fill(m_addedSinceCombo, {{tr2("filter.added_any"), 0}, {tr2("filter.added_7"), 7}, {tr2("filter.added_30"), 30},
                             {tr2("filter.added_90"), 90}, {tr2("filter.added_365"), 365}});
    QList<QPair<QString, QVariant>> libRates{{tr2("filter.librate_any"), 0}};
    QList<QPair<QString, QVariant>> myRates{{tr2("filter.myrating_any"), 0}};
    for (int value = 1; value <= 5; ++value) {
        libRates << qMakePair(tr2("filter.librate_min").arg(QString(value, QChar(0x2606))), QVariant(value));
        myRates << qMakePair(tr2("filter.myrating_min").arg(QString(value, QChar(0x2605))), QVariant(value));
    }
    fill(m_libRateCombo, libRates);
    fill(m_myRatingCombo, myRates);
    fill(m_readCombo, {{tr2("filter.read_any"), 0}, {tr2("filter.read_yes"), 1}, {tr2("filter.read_no"), 2},
                       {tr2("filter.read_opened"), 3}});
    fill(m_alsoInCombo, {{tr2("filter.also_any"), 0}, {tr2("filter.also_yes"), 1}, {tr2("filter.also_no"), 2}});
    m_alsoInCombo->setToolTip(tr2("filter.also_tooltip"));
    m_fullTextEdit->setPlaceholderText(tr2("filter.fulltext"));
    m_fullTextEdit->setToolTip(tr2("filter.fulltext_tooltip"));
    populateGroupCombo();
    populateFolderCombo();
    populatePresets();
    m_detailsPanel->retranslate();
}

// ---- filters & presets ------------------------------------------------------------------------

void MainWindow::fillLibraryFilter(BookFilter &filter) const
{
    filter.anyText = m_anyTextEdit->text().trimmed();
    filter.annotation = m_annotationEdit->text().trimmed();
    filter.keywords = m_keywordsEdit->text().trimmed();
    filter.format = m_formatCombo->currentData().toString();
    const int days = m_addedSinceCombo->currentData().toInt();
    filter.addedSince = days > 0 ? QDate::currentDate().addDays(-days).toString(Qt::ISODate) : QString();
    filter.libRateMin = m_libRateCombo->currentData().toInt();
    filter.userRatingMin = m_myRatingCombo->currentData().toInt();
    filter.readState = m_readCombo->currentData().toInt();
    filter.groupId = m_groupCombo->currentData().toInt();
    filter.groupName.clear();
    if (filter.groupId > 0) {
        for (const UserGroup &group : m_database.isOpen() ? m_database.groups() : QList<UserGroup>()) {
            if (group.id == filter.groupId) {
                filter.groupName = group.builtin ? QString() : group.name;  // builtin: id 1 everywhere
            }
        }
    }
    filter.folder = m_folderCombo->currentData().toString();
    filter.alsoInState = m_alsoInCombo->currentData().toInt();
    filter.fullText = m_fullTextEdit->text().trimmed();
}

void MainWindow::setFiltersFrom(const BookFilter &filter)
{
    // Applied once at the end by the caller (applyFilters), not per field.
    const QSignalBlocker b1(m_titleFilterEdit), b2(m_authorFilterEdit), b3(m_seriesFilterEdit),
        b4(m_languageFilterEdit), b5(m_pubYearFromEdit), b6(m_pubYearToEdit), b7(m_addedYearFromEdit),
        b8(m_addedYearToEdit), b9(m_hideDuplicatesCheck), b10(m_anyTextEdit), b11(m_genreCombo);
    const auto year = [](int value) { return value > 0 ? QString::number(value) : QString(); };
    m_titleFilterEdit->setText(filter.title);
    m_authorFilterEdit->setText(filter.author);
    m_seriesFilterEdit->setText(filter.series);
    m_languageFilterEdit->setText(filter.language);
    m_pubYearFromEdit->setText(year(filter.publicationYearFrom));
    m_pubYearToEdit->setText(year(filter.publicationYearTo));
    m_addedYearFromEdit->setText(year(filter.addedYearFrom));
    m_addedYearToEdit->setText(year(filter.addedYearTo));
    m_hideDuplicatesCheck->setChecked(filter.hideDuplicates);
    m_anyTextEdit->setText(filter.anyText);
    m_annotationEdit->setText(filter.annotation);
    m_keywordsEdit->setText(filter.keywords);
    // Several codes = a whole category ("cat:<key>" item); one code = that genre.
    const int genreIndex = filter.genreCodes.isEmpty() ? -1
        : filter.genreCodes.size() > 1
        ? m_genreCombo->findData(QStringLiteral("cat:") + GenreCatalog::categoryKey(filter.genreCodes.first()))
        : m_genreCombo->findData(filter.genreCodes.first());
    if (genreIndex > 0) {
        m_genreCombo->setCurrentIndex(genreIndex);
    } else {
        m_genreCombo->setCurrentIndex(0);
        m_genreCombo->setEditText(filter.genre);
    }
    const auto select = [](QComboBox *combo, const QVariant &value) {
        const int index = combo->findData(value);
        combo->setCurrentIndex(index >= 0 ? index : 0);
    };
    select(m_formatCombo, filter.format);
    // A saved "added since" date is relative ("last N days") in the UI.
    int days = 0;
    if (!filter.addedSince.isEmpty()) {
        days = int(QDate::fromString(filter.addedSince, Qt::ISODate).daysTo(QDate::currentDate()));
    }
    int addedIndex = 0;
    for (int i = 1; i < m_addedSinceCombo->count(); ++i) {
        if (days > 0 && m_addedSinceCombo->itemData(i).toInt() >= days) {
            addedIndex = i;
            break;
        }
    }
    m_addedSinceCombo->setCurrentIndex(addedIndex);
    select(m_libRateCombo, filter.libRateMin);
    select(m_myRatingCombo, filter.userRatingMin);
    select(m_readCombo, filter.readState);
    select(m_groupCombo, filter.groupId);
    if (!filter.folder.isEmpty() && m_folderCombo->findData(filter.folder) < 0) {
        m_folderCombo->addItem(filter.folder, filter.folder);
    }
    select(m_folderCombo, filter.folder);
    select(m_alsoInCombo, filter.alsoInState);
    m_fullTextEdit->setText(filter.fullText);
    const bool moreUsed = !filter.annotation.isEmpty() || !filter.keywords.isEmpty() || !filter.format.isEmpty()
        || days > 0 || filter.libRateMin > 0 || filter.userRatingMin > 0 || filter.groupId > 0
        || !filter.folder.isEmpty() || filter.alsoInState > 0 || !filter.fullText.isEmpty();
    if (moreUsed) {
        m_moreFiltersButton->setChecked(true);
    }
}

void MainWindow::populateGroupCombo()
{
    if (!m_groupCombo) {
        return;
    }
    const int current = m_groupCombo->currentData().toInt();
    const QSignalBlocker blocker(m_groupCombo);
    m_groupCombo->clear();
    m_groupCombo->addItem(tr2("filter.group_any"), 0);
    if (m_database.isOpen()) {
        for (const UserGroup &group : m_database.groups()) {
            m_groupCombo->addItem(QStringLiteral("%1 (%2)").arg(group.builtin ? tr2("group.favorites") : group.name)
                                      .arg(group.bookCount),
                                  group.id);
        }
    }
    const int index = m_groupCombo->findData(current);
    m_groupCombo->setCurrentIndex(index >= 0 ? index : 0);
}

void MainWindow::populateFolderCombo()
{
    if (!m_folderCombo) {
        return;
    }
    const QString current = m_folderCombo->currentData().toString();
    const QSignalBlocker blocker(m_folderCombo);
    m_folderCombo->clear();
    m_folderCombo->addItem(tr2("filter.folder_any"), QString());
    // Folders of the active collection ("history", "devops/nginx"), indented by depth.
    if (m_database.isOpen()) {
        const QLocale locale;
        for (const auto &[folder, count] : m_database.folderCounts()) {
            const int depth = int(folder.count(QLatin1Char('/')));
            m_folderCombo->addItem(QStringLiteral("%1%2 (%3)")
                                       .arg(QString(depth * 4, QLatin1Char(' ')), folder.section(QLatin1Char('/'), -1),
                                            locale.toString(count)),
                                   folder);
        }
    }
    const int index = m_folderCombo->findData(current);
    m_folderCombo->setCurrentIndex(index >= 0 ? index : 0);
    // Librusec-like libraries keep every archive in one folder: nothing to choose.
    m_folderCombo->setVisible(m_folderCombo->count() > 1 || !current.isEmpty());
}

void MainWindow::populatePresets()
{
    const QSignalBlocker blocker(m_presetCombo);
    m_presetCombo->clear();
    m_presetCombo->addItem(tr2("filter.preset_none"));
    const QVariantMap presets = m_settings.filterPresets();
    for (auto it = presets.cbegin(); it != presets.cend(); ++it) {
        m_presetCombo->addItem(it.key());
    }
    m_deletePresetButton->setEnabled(presets.size() > 0);
}

void MainWindow::savePreset()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr2("filter.preset_save"), tr2("filter.preset_name"),
                                               QLineEdit::Normal,
                                               m_presetCombo->currentIndex() > 0 ? m_presetCombo->currentText() : QString(),
                                               &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    QVariantMap presets = m_settings.filterPresets();
    presets.insert(name, m_model->filter().toVariantMap());
    m_settings.setFilterPresets(presets);
    populatePresets();
    m_presetCombo->setCurrentIndex(m_presetCombo->findText(name));
}

void MainWindow::deletePreset()
{
    if (m_presetCombo->currentIndex() <= 0) {
        return;
    }
    QVariantMap presets = m_settings.filterPresets();
    presets.remove(m_presetCombo->currentText());
    m_settings.setFilterPresets(presets);
    populatePresets();
}

void MainWindow::applyPreset(int index)
{
    if (index <= 0) {
        return;
    }
    const QVariantMap presets = m_settings.filterPresets();
    setFiltersFrom(BookFilter::fromVariantMap(presets.value(m_presetCombo->itemText(index)).toMap()));
    applyFilters();
}

// ---- selection helpers ------------------------------------------------------------------------

QVector<int> MainWindow::selectedIds() const
{
    QVector<int> ids;
    const auto *selection = m_tableView->selectionModel();
    if (selection) {
        for (const QModelIndex &index : selection->selectedRows()) {
            const int id = m_model->bookIdAt(index.row());
            if (id >= 0) {
                ids << id;
            }
        }
        if (ids.isEmpty() && selection->currentIndex().isValid()) {
            const int id = m_model->bookIdAt(selection->currentIndex().row());
            if (id >= 0) {
                ids << id;
            }
        }
    }
    return ids;
}

QList<BookRecord> MainWindow::selectedBooks() const
{
    return booksByIds(selectedIds());
}

QList<BookRecord> MainWindow::markedBooks() const
{
    const QSet<int> checked = m_model->checkedIds();
    QVector<int> ids(checked.cbegin(), checked.cend());
    std::sort(ids.begin(), ids.end());
    return booksByIds(ids);
}

QList<BookRecord> MainWindow::booksByIds(const QVector<int> &ids) const
{
    // Global ids (BookTableModel): rows may come from several collections.
    QList<BookRecord> books;
    QString error;
    QHash<int, QVector<int>> idsBySlot;
    for (int id : ids) {
        idsBySlot[BookTableModel::slotOf(id)] << BookTableModel::localId(id);
    }
    QHash<int, QHash<int, BookRecord>> records;
    for (auto it = idsBySlot.cbegin(); it != idsBySlot.cend(); ++it) {
        if (const BookDatabase *database = databaseAt(it.key())) {
            records.insert(it.key(), database->loadBooksByIds(it.value(), &error));
        }
    }
    for (int id : ids) {
        const int slot = BookTableModel::slotOf(id);
        const auto record = records.value(slot).constFind(BookTableModel::localId(id));
        if (record != records.value(slot).constEnd()) {
            BookRecord book = *record;
            book.collection = slot;
            books << book;
        }
    }
    return books;
}

QHash<int, QStringList> MainWindow::selectedKeysBySlot() const
{
    QHash<int, QStringList> keys;
    for (const BookRecord &book : selectedBooks()) {
        QStringList &list = keys[book.collection];
        if (!list.contains(book.bookKey)) {
            list << book.bookKey;
        }
    }
    return keys;
}

void MainWindow::onCurrentBookChanged()
{
    const QModelIndex current = m_tableView->selectionModel() ? m_tableView->selectionModel()->currentIndex()
                                                              : QModelIndex();
    if (!current.isValid() || !m_database.isOpen()) {
        m_detailsPanel->clear();
        return;
    }
    const int globalId = m_model->bookIdAt(current.row());
    const int slot = BookTableModel::slotOf(globalId);
    const int id = BookTableModel::localId(globalId);
    BookDatabase *database = databaseAt(slot);
    QString error;
    const QHash<int, BookRecord> records = database ? database->loadBooksByIds({id}, &error) : QHash<int, BookRecord>();
    if (records.contains(id)) {
        BookRecord book = records.value(id);
        book.collection = slot;
        m_detailsPanel->setDatabase(database);
        m_detailsPanel->setCollectionName(m_model->sourceCount() > 1 ? m_model->sourceName(slot) : QString());
        m_detailsPanel->setFormats(book.formats.isEmpty() ? QList<BookRecord>() : database->formatSiblings(id));
        m_detailsPanel->setAlsoIn(alsoInText(book, true));
        m_detailsPanel->setTextHits(fullTextHitsHtml(book));
        m_detailsPanel->setGenreSuggestions(genreSuggestionsFor(book));
        m_detailsPanel->showBook(book);
    } else {
        m_detailsPanel->clear();
    }
}

void MainWindow::userDataChanged()
{
    m_model->reloadRows();
    populateGroupCombo();
    // Filters on rating/read/group depend on the data that just changed.
    if (m_myRatingCombo->currentIndex() > 0 || m_readCombo->currentIndex() > 0 || m_groupCombo->currentIndex() > 0) {
        m_model->refresh();
    }
}

// ---- book actions -----------------------------------------------------------------------------

void MainWindow::openCurrentBook()
{
    const QList<BookRecord> books = selectedBooks();
    if (!books.isEmpty()) {
        openBook(books.first());
    }
}

void MainWindow::openBook(const BookRecord &book)
{
    QString error;
    const QString path = BookFiles::extractForReading(book, &error);
    if (path.isEmpty()) {
        QMessageBox::warning(this, tr2("app.title"), tr2("message.open_failed").arg(error));
        return;
    }
    const QString command = m_settings.readerCommand(book.format);
    bool started = false;
    if (command.isEmpty()) {
        started = QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    } else {
        QStringList arguments = QProcess::splitCommand(command);
        bool hasPlaceholder = false;
        for (QString &argument : arguments) {
            hasPlaceholder = hasPlaceholder || argument.contains(QStringLiteral("%f"));
            argument.replace(QStringLiteral("%f"), path);
        }
        if (!hasPlaceholder) {
            arguments << path;
        }
        const QString program = arguments.isEmpty() ? QString() : arguments.takeFirst();
        started = !program.isEmpty() && QProcess::startDetached(program, arguments);
    }
    if (!started) {
        QMessageBox::warning(this, tr2("app.title"), tr2("message.open_failed").arg(path));
        return;
    }
    recordOpened(book);
}

void MainWindow::editSelectedBooks()
{
    const QList<BookRecord> books = selectedBooks();
    if (books.isEmpty()) {
        return;
    }
    BookEditDialog dialog(books, m_settings.language(), this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }
    const BookEdit edit = dialog.edit();
    if (edit.isEmpty()) {
        return;
    }
    QString error;
    QHash<int, QVector<int>> idsBySlot;
    for (const BookRecord &book : books) {
        idsBySlot[book.collection] << book.id;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    bool ok = true;
    for (auto it = idsBySlot.cbegin(); ok && it != idsBySlot.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        ok = database && database->editBooks(it.value(), edit, &error);
    }
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    m_model->reloadRows();
    onCurrentBookChanged();
    updateStatus(tr2("message.edited").arg(books.size()));
}

void MainWindow::clearSelectedEdits()
{
    const QList<BookRecord> books = selectedBooks();
    if (books.isEmpty()) {
        return;
    }
    QHash<int, QVector<int>> idsBySlot;
    for (const BookRecord &book : books) {
        idsBySlot[book.collection] << book.id;
    }
    QString error;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    bool ok = true;
    for (auto it = idsBySlot.cbegin(); ok && it != idsBySlot.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        ok = database && database->clearEdits(it.value(), &error);
    }
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    m_model->reloadRows();
    onCurrentBookChanged();
    updateStatus(tr2("message.edits_cleared").arg(books.size()));
}

namespace {
// Text prompt with a "contains" completer over existing names.
QString askName(QWidget *parent, const QString &title, const QString &label, const QString &initial,
                const QStringList &suggestions, bool *ok)
{
    QInputDialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setLabelText(label);
    dialog.setTextValue(initial);
    dialog.resize(520, dialog.height());
    if (auto *edit = dialog.findChild<QLineEdit *>()) {
        auto *completer = new QCompleter(suggestions, edit);
        completer->setFilterMode(Qt::MatchContains);
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        edit->setCompleter(completer);
    }
    *ok = dialog.exec() == QDialog::Accepted;
    return dialog.textValue().trimmed();
}
} // namespace

void MainWindow::renameAuthor()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QList<BookRecord> books = selectedBooks();
    const QString initial = books.isEmpty() ? QString() : books.first().authors.value(0, books.first().author);
    const QStringList names = m_database.authorNames(QString(), 200000);
    bool ok = false;
    const QString from = askName(this, tr2("tools.rename_author"), tr2("message.rename_author_from"), initial, names, &ok);
    if (!ok || from.isEmpty()) {
        return;
    }
    const QString to = askName(this, tr2("tools.rename_author"), tr2("message.rename_to").arg(from), from, names, &ok);
    if (!ok || to.isEmpty() || to == from) {
        return;
    }
    int changed = 0;
    QString error;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool done = m_database.renameAuthor(from, to, &changed, &error);
    QApplication::restoreOverrideCursor();
    if (!done) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    m_model->refresh();
    updateStatus(tr2("message.renamed").arg(changed));
}

void MainWindow::renameSeries()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QList<BookRecord> books = selectedBooks();
    const QString initial = books.isEmpty() ? QString() : books.first().series;
    const QStringList names = m_database.seriesNames(QString(), 200000);
    bool ok = false;
    const QString from = askName(this, tr2("tools.rename_series"), tr2("message.rename_series_from"), initial, names, &ok);
    if (!ok || from.isEmpty()) {
        return;
    }
    const QString to = askName(this, tr2("tools.rename_series"), tr2("message.rename_to").arg(from), from, names, &ok);
    if (!ok || to.isEmpty() || to == from) {
        return;
    }
    int changed = 0;
    QString error;
    if (!m_database.renameSeries(from, to, &changed, &error)) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    m_model->refresh();
    updateStatus(tr2("message.renamed").arg(changed));
}

void MainWindow::setRatingOfSelected(int rating)
{
    const QHash<int, QStringList> keys = selectedKeysBySlot();
    QString error;
    bool changed = false;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        changed = (database && database->setRating(it.value(), rating, &error)) || changed;
    }
    if (changed) {
        userDataChanged();
        onCurrentBookChanged();
    }
}

void MainWindow::setReadOfSelected(bool read)
{
    const QHash<int, QStringList> keys = selectedKeysBySlot();
    QString error;
    bool changed = false;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        changed = (database && database->setRead(it.value(), read, &error)) || changed;
    }
    if (changed) {
        userDataChanged();
        onCurrentBookChanged();
    }
}

int MainWindow::groupIdIn(BookDatabase *database, int activeGroupId, bool create)
{
    // Groups belong to a collection; the same group elsewhere is the one with the same name
    // (Favorites is id 1 everywhere).
    if (database == &m_database || activeGroupId == 1) {
        return activeGroupId;
    }
    QString name;
    for (const UserGroup &group : m_database.groups()) {
        if (group.id == activeGroupId) {
            name = group.name;
        }
    }
    if (name.isEmpty()) {
        return -1;
    }
    for (const UserGroup &group : database->groups()) {
        if (group.name == name) {
            return group.id;
        }
    }
    QString error;
    return create ? database->createGroup(name, &error) : -1;
}

void MainWindow::addSelectedToGroup(int groupId)
{
    const QHash<int, QStringList> keys = selectedKeysBySlot();
    QString error;
    bool changed = false;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        const int id = database ? groupIdIn(database, groupId, true) : -1;
        changed = (id > 0 && database->addToGroup(id, it.value(), &error)) || changed;
    }
    if (changed) {
        userDataChanged();
        onCurrentBookChanged();
    }
}

void MainWindow::removeSelectedFromGroup(int groupId)
{
    const QHash<int, QStringList> keys = selectedKeysBySlot();
    QString error;
    bool changed = false;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it) {
        BookDatabase *database = databaseAt(it.key());
        const int id = database ? groupIdIn(database, groupId, false) : -1;
        changed = (id > 0 && database->removeFromGroup(id, it.value(), &error)) || changed;
    }
    if (changed) {
        userDataChanged();
        onCurrentBookChanged();
    }
}

void MainWindow::addSelectedToNewGroup()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr2("group.new"), tr2("group.name_prompt"), QLineEdit::Normal,
                                               QString(), &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }
    QString error;
    const int id = m_database.createGroup(name, &error);
    if (id < 0) {
        QMessageBox::warning(this, tr2("app.title"), error);
        return;
    }
    addSelectedToGroup(id);
}

void MainWindow::manageGroups()
{
    if (!m_database.isOpen()) {
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("tools.groups"));
    dialog.resize(420, 360);
    auto *layout = new QVBoxLayout(&dialog);
    auto *list = new QListWidget(&dialog);
    layout->addWidget(list);
    const auto reload = [&]() {
        list->clear();
        for (const UserGroup &group : m_database.groups()) {
            auto *item = new QListWidgetItem(
                QStringLiteral("%1 (%2)").arg(group.builtin ? tr2("group.favorites") : group.name).arg(group.bookCount),
                list);
            item->setData(Qt::UserRole, group.id);
            item->setData(Qt::UserRole + 1, group.builtin);
            item->setData(Qt::UserRole + 2, group.name);
        }
    };
    reload();
    auto *buttons = new QHBoxLayout;
    auto *add = new QPushButton(tr2("group.new"), &dialog);
    auto *rename = new QPushButton(tr2("group.rename"), &dialog);
    auto *remove = new QPushButton(tr2("group.delete"), &dialog);
    auto *show = new QPushButton(tr2("group.show"), &dialog);
    for (QPushButton *button : {add, rename, remove, show}) {
        buttons->addWidget(button);
    }
    layout->addLayout(buttons);
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    layout->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QString error;
    connect(add, &QPushButton::clicked, &dialog, [&]() {
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr2("group.new"), tr2("group.name_prompt"),
                                                   QLineEdit::Normal, QString(), &ok);
        if (ok && m_database.createGroup(name, &error) < 0) {
            QMessageBox::warning(&dialog, tr2("app.title"), error);
        }
        reload();
    });
    connect(rename, &QPushButton::clicked, &dialog, [&]() {
        QListWidgetItem *item = list->currentItem();
        if (!item || item->data(Qt::UserRole + 1).toBool()) {
            return;
        }
        bool ok = false;
        const QString name = QInputDialog::getText(&dialog, tr2("group.rename"), tr2("group.name_prompt"),
                                                   QLineEdit::Normal, item->data(Qt::UserRole + 2).toString(), &ok);
        if (ok && !m_database.renameGroup(item->data(Qt::UserRole).toInt(), name, &error)) {
            QMessageBox::warning(&dialog, tr2("app.title"), error);
        }
        reload();
    });
    connect(remove, &QPushButton::clicked, &dialog, [&]() {
        QListWidgetItem *item = list->currentItem();
        if (!item
            || QMessageBox::question(&dialog, tr2("app.title"), tr2("group.delete_confirm").arg(item->text()))
                != QMessageBox::Yes) {
            return;
        }
        m_database.deleteGroup(item->data(Qt::UserRole).toInt(), &error);
        reload();
    });
    connect(show, &QPushButton::clicked, &dialog, [&]() {
        if (QListWidgetItem *item = list->currentItem()) {
            populateGroupCombo();
            const int index = m_groupCombo->findData(item->data(Qt::UserRole).toInt());
            m_groupCombo->setCurrentIndex(qMax(0, index));
            m_moreFiltersButton->setChecked(true);
            dialog.accept();
        }
    });
    dialog.exec();
    populateGroupCombo();
    applyFilters();
    onCurrentBookChanged();
}

void MainWindow::showTableContextMenu(const QPoint &position)
{
    if (!m_database.isOpen() || !m_tableView->indexAt(position).isValid()) {
        return;
    }
    const QList<BookRecord> books = selectedBooks();
    if (books.isEmpty()) {
        return;
    }
    QMenu menu(this);
    menu.addAction(tr2("menu.open"), this, &MainWindow::openCurrentBook);
    const BookRecord &first = books.first();
    BookDatabase *firstDatabase = databaseOf(first);
    const QList<BookRecord> siblings =
        firstDatabase && !first.formats.isEmpty() ? firstDatabase->formatSiblings(first.id) : QList<BookRecord>();
    if (siblings.size() > 1) {
        QMenu *openAs = menu.addMenu(tr2("menu.open_as"));
        for (const BookRecord &sibling : siblings) {
            openAs->addAction(sibling.format.toUpper(), this, [this, sibling, slot = first.collection]() {
                BookRecord book = sibling;
                book.collection = slot;
                openBook(book);
            });
        }
    }
    if (first.entryPath.isEmpty()) {
        menu.addAction(tr2("menu.show_in_folder"), this, [path = first.archivePath]() {
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
        });
    }
    menu.addAction(tr2("menu.toggle_export"), this, &MainWindow::toggleSelectedRowsForExport);
    menu.addAction(tr2("kindle.send"), this, &MainWindow::sendSelectedToKindle);
    menu.addAction(tr2("kindle.save_upload"), this, &MainWindow::saveSelectedForKindleUpload);
    addDeviceActions(menu);
    QMenu *exportMenu = menu.addMenu(tr2("menu.export_as"));
    const QList<QPair<QString, QString>> formats{
        {QStringLiteral("FB2"), QStringLiteral("fb2")},
        {QStringLiteral("FB2.ZIP"), QStringLiteral("fb2.zip")},
        {QStringLiteral("EPUB"), QStringLiteral("epub")},
        {QStringLiteral("AZW3 — Kindle"), QStringLiteral("azw3")},
        {QStringLiteral("MOBI — Kindle (old)"), QStringLiteral("mobi")},
    };
    for (const auto &[label, format] : formats) {
        exportMenu->addAction(label, this, [this, format]() { exportBooks(selectedIds(), format); });
    }
    menu.addSeparator();
    QMenu *ratingMenu = menu.addMenu(tr2("menu.rating"));
    for (int rating = 5; rating >= 1; --rating) {
        ratingMenu->addAction(QString(rating, QChar(0x2605)), this, [this, rating]() { setRatingOfSelected(rating); });
    }
    ratingMenu->addAction(tr2("menu.rating_none"), this, [this]() { setRatingOfSelected(0); });
    menu.addAction(tr2("menu.mark_read"), this, [this]() { setReadOfSelected(true); });
    menu.addAction(tr2("menu.mark_unread"), this, [this]() { setReadOfSelected(false); });
    if (std::any_of(books.cbegin(), books.cend(), [](const BookRecord &book) { return !book.openedAt.isEmpty(); })) {
        menu.addAction(tr2("menu.clear_history"), this, &MainWindow::clearHistoryOfSelected);
    }
    QMenu *addMenu = menu.addMenu(tr2("menu.add_group"));
    QMenu *removeMenu = menu.addMenu(tr2("menu.remove_group"));
    for (const UserGroup &group : m_database.groups()) {
        const QString name = group.builtin ? tr2("group.favorites") : group.name;
        addMenu->addAction(name, this, [this, id = group.id]() { addSelectedToGroup(id); });
        removeMenu->addAction(name, this, [this, id = group.id]() { removeSelectedFromGroup(id); });
    }
    addMenu->addSeparator();
    addMenu->addAction(tr2("menu.new_group"), this, &MainWindow::addSelectedToNewGroup);
    menu.addSeparator();
    menu.addAction(tr2("menu.edit"), this, &MainWindow::editSelectedBooks);
    if (std::any_of(books.cbegin(), books.cend(), [](const BookRecord &book) { return book.genre.isEmpty(); })) {
        menu.addAction(tr2("suggest.menu"), this, &MainWindow::suggestGenresForSelected);
    }
    menu.addAction(tr2("menu.clear_edits"), this, &MainWindow::clearSelectedEdits);
    {
        bool oneCollection = true;
        for (const BookRecord &book : books) {
            oneCollection = oneCollection && book.collection == first.collection;
        }
        if (books.size() > 1 && oneCollection) {
            menu.addAction(tr2("menu.combine_formats"), this, &MainWindow::combineSelectedFormats);
        }
        if (siblings.size() > 1) {
            menu.addAction(tr2("menu.separate_formats"), this, &MainWindow::separateSelectedFormats);
        }
    }
    menu.addAction(tr2("tools.rename_author"), this, &MainWindow::renameAuthor);
    if (!books.first().series.isEmpty()) {
        menu.addAction(tr2("tools.rename_series"), this, &MainWindow::renameSeries);
    }
    menu.addSeparator();
    if (!books.first().libId.isEmpty()) {
        menu.addAction(tr2("menu.librusec"), this, [id = books.first().libId]() {
            QDesktopServices::openUrl(QUrl(QStringLiteral("http://lib.rus.ec/b/%1").arg(id)));
        });
    }
    menu.addAction(tr2("menu.copy_path"), this, [book = books.first()]() {
        QApplication::clipboard()->setText(
            book.entryPath.isEmpty() ? book.archivePath
                                     : book.archivePath + QLatin1Char('/') + ArchiveScanner::displayEntryPath(book.entryPath));
    });
    menu.exec(m_tableView->viewport()->mapToGlobal(position));
}

// ---- tools ------------------------------------------------------------------------------------

void MainWindow::showStatistics()
{
    if (!m_database.isOpen()) {
        return;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const BookDatabase::Statistics stats = m_database.statistics();
    QApplication::restoreOverrideCursor();
    const QLocale locale;
    QString html = QStringLiteral("<h3>%1</h3><table cellspacing=4>").arg(m_settings.collectionName().toHtmlEscaped());
    const auto row = [&](const char *key, const QString &value) {
        html += QStringLiteral("<tr><td>%1</td><td align=right><b>%2</b></td></tr>").arg(tr2(key).toHtmlEscaped(), value);
    };
    row("stats.books", locale.toString(stats.books));
    row("stats.authors", locale.toString(stats.authors));
    row("stats.series", locale.toString(stats.series));
    row("stats.genres", locale.toString(stats.genres));
    row("stats.archives", locale.toString(stats.archives));
    row("stats.size", locale.formattedDataSize(stats.totalSize));
    row("stats.duplicates", locale.toString(stats.duplicates));
    row("stats.epub", locale.toString(stats.epub));
    row("stats.read", locale.toString(stats.read));
    row("stats.rated", locale.toString(stats.rated));
    row("stats.in_groups", locale.toString(stats.inGroups));
    row("stats.edited", locale.toString(stats.edited));
    row("stats.last_scan", stats.lastScan.toHtmlEscaped());
    html += QStringLiteral("</table><h4>%1</h4><table cellspacing=4>").arg(tr2("stats.languages").toHtmlEscaped());
    for (const auto &[language, count] : stats.languages) {
        html += QStringLiteral("<tr><td>%1</td><td align=right>%2</td></tr>").arg(language.toHtmlEscaped(), locale.toString(count));
    }
    html += QStringLiteral("</table><h4>%1</h4><table cellspacing=4>").arg(tr2("stats.added_by_year").toHtmlEscaped());
    for (const auto &[year, count] : stats.addedByYear) {
        html += QStringLiteral("<tr><td>%1</td><td align=right>%2</td></tr>").arg(year.toHtmlEscaped(), locale.toString(count));
    }
    html += QStringLiteral("</table>");
    QDialog dialog(this);
    dialog.setWindowTitle(tr2("tools.statistics"));
    dialog.resize(460, 620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *browser = new QTextBrowser(&dialog);
    browser->setHtml(html);
    layout->addWidget(browser);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void MainWindow::exportBookList()
{
    if (!m_database.isOpen() || m_model->rowCount() == 0) {
        return;
    }
    QString selectedFilter;
    const QString path = QFileDialog::getSaveFileName(
        this, tr2("tools.export_list"), QDir(m_settings.exportFolder()).filePath(QStringLiteral("books.html")),
        QStringLiteral("HTML (*.html);;CSV (*.csv)"), &selectedFilter);
    if (path.isEmpty()) {
        return;
    }
    const QString format = path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive) || selectedFilter.startsWith(QStringLiteral("CSV"))
        ? QStringLiteral("csv")
        : QStringLiteral("html");
    QVector<int> ids;
    ids.reserve(m_model->rowCount());
    for (int row = 0; row < m_model->rowCount(); ++row) {
        ids << m_model->bookIdAt(row);
    }
    QString error;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const AppLanguage language = m_settings.language();
    const bool ok = BookFiles::exportBookList(
        [this](const QVector<int> &globalIds) {
            QHash<int, QVector<int>> bySlot;
            for (int id : globalIds) {
                bySlot[BookTableModel::slotOf(id)] << BookTableModel::localId(id);
            }
            QHash<int, BookRecord> result;
            for (auto it = bySlot.cbegin(); it != bySlot.cend(); ++it) {
                const BookDatabase *database = databaseAt(it.key());
                if (!database) {
                    continue;
                }
                const QHash<int, BookRecord> records = database->loadBooksByIds(it.value(), nullptr);
                for (auto record = records.cbegin(); record != records.cend(); ++record) {
                    result.insert(BookTableModel::globalId(it.key(), record.key()), record.value());
                }
            }
            return result;
        },
        ids, format, path,
                                              [language](const QString &codes) {
                                                  return GenreCatalog::displayList(codes, language);
                                              },
                                              &error);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    updateStatus(tr2("message.list_exported").arg(ids.size()).arg(path));
}

void MainWindow::exportUserData()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this, tr2("tools.export_userdata"),
        QDir::home().filePath(QStringLiteral("libkeeper-userdata-%1.json").arg(QDate::currentDate().toString(Qt::ISODate))),
        QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)
        || file.write(QJsonDocument(m_database.exportUserData()).toJson(QJsonDocument::Indented)) < 0 || !file.commit()) {
        QMessageBox::critical(this, tr2("app.title"), file.errorString());
        return;
    }
    updateStatus(tr2("message.userdata_exported").arg(path));
}

void MainWindow::importUserData()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QString path = QFileDialog::getOpenFileName(this, tr2("tools.import_userdata"), QDir::homePath(),
                                                      QStringLiteral("JSON (*.json)"));
    if (path.isEmpty()) {
        return;
    }
    QFile file(path);
    QJsonParseError parseError;
    const QJsonDocument document = file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll(), &parseError)
                                                                  : QJsonDocument();
    QString error = document.isObject() ? QString() : parseError.errorString();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool ok = document.isObject() && m_database.importUserData(document.object(), &error);
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    populateGroupCombo();
    m_model->refresh();
    updateStatus(tr2("message.userdata_imported").arg(path));
}

void MainWindow::relocateLibrary()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QString current = m_database.libraryRoot();
    const QString folder = QFileDialog::getExistingDirectory(this, tr2("tools.relocate"),
                                                             QFileInfo::exists(current) ? current : QDir::homePath());
    if (folder.isEmpty()) {
        return;
    }
    QString error;
    if (!m_database.relocateLibrary(ArchiveScanner::canonicalDirectory(folder), &error)) {
        QMessageBox::warning(this, tr2("app.title"), tr2("message.relocate_failed").arg(error));
        return;
    }
    m_lastLibraryDirectory = m_database.libraryRoot();
    m_model->reloadRows();
    onCurrentBookChanged();
    updateStatus(tr2("message.relocate_done").arg(m_database.libraryRoot()));
}

void MainWindow::checkLibraryLocation()
{
    const QString root = m_database.libraryRoot();
    if (!m_database.isOpen() || root.isEmpty() || QFileInfo::exists(root) || m_database.totalBookCount() == 0) {
        return;
    }
    if (QMessageBox::question(this, tr2("app.title"), tr2("message.relocate_prompt").arg(root)) == QMessageBox::Yes) {
        relocateLibrary();
    }
}

void MainWindow::syncInpxNow()
{
    if (!m_database.isOpen()) {
        return;
    }
    const QString root = m_database.libraryRoot();
    const QString dbPath = m_database.databasePath();
    Inpx::SyncResult result;
    QString error;
    bool ok = false;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QEventLoop loop;
    QThread *thread = QThread::create([&]() {
        BookDatabase connection;
        ok = connection.open(dbPath, &error) && Inpx::syncCatalog(connection, root, true, &result, &error);
    });
    connect(thread, &QThread::finished, &loop, &QEventLoop::quit);
    updateStatus(tr2("stage.catalog") + QStringLiteral("…"));
    thread->start();
    loop.exec(QEventLoop::ExcludeUserInputEvents);
    thread->wait();
    delete thread;
    QApplication::restoreOverrideCursor();
    if (!ok) {
        QMessageBox::critical(this, tr2("app.title"), error);
        return;
    }
    if (result.inpxPath.isEmpty()) {
        QMessageBox::information(this, tr2("app.title"), tr2("message.inpx_sync_none"));
        return;
    }
    m_model->reloadRows();
    updateStatus(tr2("message.inpx_sync_done").arg(QFileInfo(result.inpxPath).fileName()).arg(result.updatedBooks));
}

