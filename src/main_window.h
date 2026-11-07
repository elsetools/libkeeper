#pragma once

#include "appsettings.h"
#include "book_database.h"
#include "library_updater.h"

#include <QList>
#include <QMainWindow>
#include <QModelIndex>

class QCheckBox;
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
    void openSettings();
    void applyFilters();
    void importFromInpx();
    void verifyAgainstInpx();
    void compactDatabase();
    void onDatabaseLoadFinished(const QString &errorMessage);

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
