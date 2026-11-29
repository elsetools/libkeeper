#pragma once

#include "appsettings.h"
#include "book_database.h"
#include "book_details_panel.h"
#include "library_updater.h"
#include "reader_devices.h"

#include <QList>
#include <QMainWindow>
#include <QModelIndex>
#include <QFutureWatcher>
#include <QHash>
#include <QPair>
#include <QSet>

#include <atomic>

#include <functional>
#include <memory>
#include <vector>

class QCheckBox;
class QVBoxLayout;
class QHBoxLayout;
class QMenu;
class QAction;
class QComboBox;
class QLineEdit;
class QLabel;
class QPushButton;
class QProgressDialog;
class QTableView;
class QShowEvent;
class QCloseEvent;
class QTimer;
class BookTableModel;
class BookDetailsPanel;
class QSplitter;
class QToolButton;
class QDragEnterEvent;
class QDropEvent;
class QFileSystemWatcher;
class CollectionInsights;
class FullTextIndex;

// Runs `work` on a worker thread while a modal busy dialog is shown.
void runBusy(QWidget *parent, const QString &title, const QString &label, const std::function<void()> &work);

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

    // Builds "<template>.fb2" relative export path for a record (pure; used by export thread).
    static QString exportRelativePath(const QString &pathTemplate, const BookRecord &record);

private slots:
    void updateDatabase();
    void openDatabase();
    void exportSelectedBooks();
    void exportBooks(const QVector<int> &ids, const QString &format);
    void openSettings();
    bool openSettingsAt(int tab);
    void applyFilters();
    void importFromInpx();
    void verifyAgainstInpx();
    void compactDatabase();
    void onDatabaseLoadFinished(const QString &errorMessage);

    // ---- library features (main_window_library.cpp) ----
    void openCurrentBook();
    void editSelectedBooks();
    void clearSelectedEdits();
    void renameAuthor();
    void renameSeries();
    void setRatingOfSelected(int rating);
    void setReadOfSelected(bool read);
    void addSelectedToGroup(int groupId);
    void removeSelectedFromGroup(int groupId);
    void addSelectedToNewGroup();
    void manageGroups();
    void showStatistics();
    void exportBookList();
    void exportUserData();
    void importUserData();
    void relocateLibrary();
    void syncInpxNow();
    void savePreset();
    void deletePreset();
    void applyPreset(int index);
    // collections (main_window_collections.cpp)
    void switchCollection(int index);
    void newCollection();
    void editCollection();
    void deleteCollection();
    void setCollectionVisible(const QString &id, bool visible);
    void importFiles();
    void combineSelectedFormats();
    void separateSelectedFormats();
    void showTableContextMenu(const QPoint &position);
    void onCurrentBookChanged();

private:
    void buildUi();
    void retranslateUi();
    void loadSavedDatabase();
    void startDatabaseLoad(const QString &databasePath);
    void applyDatabaseSettings(const QString &databasePath);
    void runIncrementalUpdate(const QString &libraryPath, int threadCount, bool preselectRetry = false);
    // Opens (creating when missing) the active collection's database and indexes the folder.
    bool indexCollection(const QString &dbPath, const QString &archiveFolder, int threadCount, bool fullRebuild);
    // A database file chosen with "Open database…": its collection, or a new one for it.
    void openDatabaseAsCollection(const QString &dbPath);
    // Opens the active collection's database (closing the current one).
    void reloadActiveCollection();
    void runScan(const LibraryUpdater::Job &job);
    void populateGenreCombo();
    void populateLanguageCombo();
    void attachModel();
    void detachModel();
    QString stageText(const QString &stage, int processed, int total) const;
    void updateStatus(const QString &message);
    void updateBooksInViewStatus();
    void toggleSelectedRowsForExport();
    void openBookByIndex(const QModelIndex &index);
    void saveUiState();
    void restoreUiState();
    // library features
    void buildLibraryUi(QWidget *central, QVBoxLayout *rootLayout, QHBoxLayout *buttonLayout, QHBoxLayout *yearsLayout);
    void retranslateLibraryUi();
    void populateGroupCombo();
    void populatePresets();
    void populateCollections();
    void populateCollectionsMenu();
    void updateCollectionsButton();
    void populateFolderCombo();
    // Opens the visible collections other than the active one and hands them to the model.
    void openExtraCollections();
    void closeExtraCollections();
    // Why two collections cannot be open together ("" = they can): same database file,
    // same or nested library folder.
    QString collectionConflict(const QString &first, const QString &second) const;
    QString collectionLibraryPath(const QString &id) const;
    BookDatabase *databaseAt(int slot);
    const BookDatabase *databaseAt(int slot) const;
    BookDatabase *databaseOf(const BookRecord &book) { return databaseAt(book.collection); }
    int groupIdIn(BookDatabase *database, int activeGroupId, bool create);
    // Copies files into the active collection's library folder and indexes them.
    void importPaths(const QStringList &paths);
    void openBook(const BookRecord &book);
    // ---- cross-collection features (main_window_extras.cpp) ----
    QString collectionIdAt(int slot) const;
    int slotOfCollection(const QString &id) const;  // -1 = not open
    void scheduleInsightsRebuild();
    void rebuildInsights();
    void onInsightsReady();
    QString alsoInText(const BookRecord &book, bool withFormats = false) const;
    BookFilter adjustFilterForSlot(int slot, const BookFilter &filter) const;
    static std::shared_ptr<const QSet<int>> intersectIds(const std::shared_ptr<const QSet<int>> &a,
                                                         const std::shared_ptr<const QSet<int>> &b);
    std::shared_ptr<const QSet<int>> fullTextIds(int slot, const QString &query) const;
    FullTextIndex *fullTextIndexFor(int slot) const;  // nullptr = the collection has no index
    QString fullTextHitsHtml(const BookRecord &book) const;
    void showFullTextDialog();
    void startFullTextIndexing(const QString &databasePath, const QStringList &formats, bool quiet);
    QList<BookDetailsPanel::Suggestion> genreSuggestionsFor(const BookRecord &book) const;
    void applyGenreToBook(const BookRecord &book, const QString &code);
    void suggestGenresForSelected();
    void recordOpened(const BookRecord &book);
    void clearHistoryOfSelected();
    void applyColumnVisibility();
    void showHeaderMenu(const QPoint &position);
    bool watchEnabled(const QString &collectionId) const;
    void setupFolderWatching();
    void onWatchedFolderChanged(const QString &path);
    void runWatchedUpdates();
    void scheduleWatchedUpdate(const QString &collectionId);
    // Indexes new/changed files of an open collection without a dialog (separate DB connection).
    bool startBackgroundUpdate(const QString &collectionId, bool reportNothing);
    void findIdenticalFiles();
    // Connected e-readers (main_window_devices.cpp)
    void setupDeviceWatching();
    void refreshDevices();
    void populateDevicesMenu();
    void addDeviceActions(QMenu &menu);
    void sendSelectedToDevice(const ReaderDevice &device);
    void sendBooksToDevice(const ReaderDevice &device, const QList<BookRecord> &books);
    void updateDevicesButton();
    // Library catalog as an e-book; with a device, it is sent there in the device's format.
    void createCatalog(const ReaderDevice *device = nullptr);
    void showBooksOnDevice(const ReaderDevice &device);
    QStringList libraryFoldersOfCollections() const;
    // Send to Kindle (main_window_kindle.cpp)
    bool editKindleSettings();
    void sendSelectedToKindle();
    void saveSelectedForKindleUpload();  // EPUBs for Amazon's Send to Kindle page
    void kindleSelected(bool upload);
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void fillLibraryFilter(BookFilter &filter) const;
    void setFiltersFrom(const BookFilter &filter);
    void userDataChanged();
    void checkLibraryLocation();
    QList<BookRecord> selectedBooks() const;
    QList<BookRecord> markedBooks() const;  // checked for export
    QList<BookRecord> booksByIds(const QVector<int> &ids) const;
    // Selected books grouped by collection slot → their book keys.
    QHash<int, QStringList> selectedKeysBySlot() const;
    QVector<int> selectedIds() const;
    QString tr2(const char *key) const;
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

    AppSettings m_settings;
    BookDatabase m_database;
    QString m_lastLibraryDirectory;
    QString m_exportTemplate;
    QString m_pendingDatabasePath;

    QPushButton *m_exportButton = nullptr;
    QPushButton *m_toolsButton = nullptr;
    QPushButton *m_settingsButton = nullptr;
    QAction *m_importInpxAction = nullptr;
    QAction *m_verifyInpxAction = nullptr;
    QAction *m_compactAction = nullptr;
    QLineEdit *m_titleFilterEdit = nullptr;
    QLineEdit *m_authorFilterEdit = nullptr;
    QLineEdit *m_seriesFilterEdit = nullptr;
    QComboBox *m_genreCombo = nullptr;
    QComboBox *m_languageCombo = nullptr;  // editable: m_languageFilterEdit is its line edit
    QLineEdit *m_languageFilterEdit = nullptr;
    QLineEdit *m_pubYearFromEdit = nullptr;
    QLineEdit *m_pubYearToEdit = nullptr;
    QLineEdit *m_addedYearFromEdit = nullptr;
    QLineEdit *m_addedYearToEdit = nullptr;
    QCheckBox *m_hideDuplicatesCheck = nullptr;
    QLineEdit *m_anyTextEdit = nullptr;
    QToolButton *m_moreFiltersButton = nullptr;
    QWidget *m_moreFiltersWidget = nullptr;
    QLineEdit *m_annotationEdit = nullptr;
    QLineEdit *m_keywordsEdit = nullptr;
    QComboBox *m_formatCombo = nullptr;
    QComboBox *m_addedSinceCombo = nullptr;
    QComboBox *m_libRateCombo = nullptr;
    QComboBox *m_myRatingCombo = nullptr;
    QComboBox *m_readCombo = nullptr;
    QComboBox *m_groupCombo = nullptr;
    QComboBox *m_presetCombo = nullptr;
    QPushButton *m_savePresetButton = nullptr;
    QPushButton *m_deletePresetButton = nullptr;
    QComboBox *m_collectionCombo = nullptr;
    QLabel *m_collectionLabel = nullptr;
    QPushButton *m_collectionsButton = nullptr;
    QMenu *m_collectionsMenu = nullptr;
    QComboBox *m_folderCombo = nullptr;
    // Visible collections besides the active one: model slot i + 1.
    QStringList m_extraIds;
    std::vector<std::unique_ptr<BookDatabase>> m_extraDatabases;
    QSplitter *m_splitter = nullptr;
    BookDetailsPanel *m_detailsPanel = nullptr;
    QMenu *m_toolsMenu = nullptr;
    QList<QPair<QAction *, QString>> m_translatedActions;  // action, text key
    QLabel *m_statusLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QTableView *m_tableView = nullptr;
    BookTableModel *m_model = nullptr;
    QTimer *m_filterTimer = nullptr;
    QProgressDialog *m_loadingProgressDialog = nullptr;
    bool m_startupLoadTriggered = false;
    // cross-collection features
    std::shared_ptr<const CollectionInsights> m_insights;
    QFutureWatcher<std::shared_ptr<const CollectionInsights>> *m_insightsWatcher = nullptr;
    std::shared_ptr<std::atomic_bool> m_insightsCancel;
    bool m_insightsRebuildPending = false;
    QString m_insightsSignature;
    QTimer *m_insightsTimer = nullptr;
    QHash<QString, std::shared_ptr<const QSet<int>>> m_alsoInSets;  // collection id → ids also elsewhere
    QSet<int> m_autoHiddenColumns;   // not applicable now (one collection, only FB2, …)
    QSet<int> m_userHiddenColumns;   // hidden from the header menu
    QComboBox *m_alsoInCombo = nullptr;
    QLineEdit *m_fullTextEdit = nullptr;
    QFileSystemWatcher *m_folderWatcher = nullptr;
    QTimer *m_watchTimer = nullptr;
    QHash<QString, QString> m_watchedRoots;  // canonical library folder → collection id
    QSet<QString> m_watchDirty;              // collections with changed folders
    std::unique_ptr<BookDatabase> m_backgroundDatabase;    // declared before the updater: destroyed after it
    std::unique_ptr<LibraryUpdater> m_backgroundUpdater;
    mutable QHash<QString, std::shared_ptr<FullTextIndex>> m_fullTextIndexes;     // library DB path → index
    mutable QHash<QString, std::shared_ptr<const QSet<int>>> m_fullTextCache;    // index path + query → ids
    bool m_fullTextRunning = false;
    std::shared_ptr<std::atomic_bool> m_fullTextCancel;
    QPushButton *m_devicesButton = nullptr;
    QMenu *m_devicesMenu = nullptr;
    QTimer *m_deviceTimer = nullptr;
    QList<ReaderDevice> m_devices;
    QList<UsbReader> m_unmountedReaders;  // plugged in (USB ids) but not mounted
    bool m_queryRunning = false;
    qint64 m_lastQueryMs = -1;
};
