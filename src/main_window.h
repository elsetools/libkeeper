#pragma once

#include "appsettings.h"
#include "book_database.h"
#include "library_updater.h"

#include <QList>
#include <QMainWindow>
#include <QModelIndex>
#include <QPair>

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

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

    // Builds "<template>.fb2" relative export path for a record (pure; used by export thread).
    static QString exportRelativePath(const QString &pathTemplate, const BookRecord &record);

private slots:
    void createDatabase();
    void updateDatabase();
    void openDatabase();
    void exportSelectedBooks();
    void exportBooks(const QVector<int> &ids, const QString &format);
    void openSettings();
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
    void switchProfile(int index);
    void newProfile();
    void renameProfile();
    void deleteProfile();
    void showTableContextMenu(const QPoint &position);
    void onCurrentBookChanged();

private:
    void buildUi();
    void retranslateUi();
    void loadSavedDatabase();
    void startDatabaseLoad(const QString &databasePath);
    void applyDatabaseSettings(const QString &databasePath);
    void runIncrementalUpdate(const QString &libraryPath, int threadCount, bool preselectRetry = false);
    void runScan(const LibraryUpdater::Job &job);
    void populateGenreCombo();
    void attachModel();
    void detachModel();
    QString stageText(const QString &stage, int processed, int total) const;
    void updateStatus(const QString &message);
    void updateBooksInViewStatus();
    void toggleSelectedRowsForExport();
    void toggleRowExportByIndex(const QModelIndex &index);
    void saveUiState();
    void restoreUiState();
    // library features
    void buildLibraryUi(QWidget *central, QVBoxLayout *rootLayout, QHBoxLayout *buttonLayout, QHBoxLayout *yearsLayout);
    void retranslateLibraryUi();
    void populateGroupCombo();
    void populatePresets();
    void populateProfiles();
    void fillLibraryFilter(BookFilter &filter) const;
    void setFiltersFrom(const BookFilter &filter);
    void userDataChanged();
    void checkLibraryLocation();
    QList<BookRecord> selectedBooks() const;
    QStringList selectedKeys() const;
    QVector<int> selectedIds() const;
    QString tr2(const char *key) const;
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

    AppSettings m_settings;
    BookDatabase m_database;
    QString m_lastLibraryDirectory;
    QString m_exportTemplate;
    QString m_pendingDatabasePath;

    QPushButton *m_createDbButton = nullptr;
    QPushButton *m_updateDbButton = nullptr;
    QPushButton *m_openDbButton = nullptr;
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
    QComboBox *m_profileCombo = nullptr;
    QLabel *m_profileLabel = nullptr;
    QSplitter *m_splitter = nullptr;
    BookDetailsPanel *m_detailsPanel = nullptr;
    QMenu *m_toolsMenu = nullptr;
    QMenu *m_profileMenu = nullptr;
    QList<QPair<QAction *, QString>> m_translatedActions;  // action, text key
    QLabel *m_statusLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QTableView *m_tableView = nullptr;
    BookTableModel *m_model = nullptr;
    QTimer *m_filterTimer = nullptr;
    QProgressDialog *m_loadingProgressDialog = nullptr;
    bool m_startupLoadTriggered = false;
    bool m_queryRunning = false;
    qint64 m_lastQueryMs = -1;
};
