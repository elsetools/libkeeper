#pragma once

#include "appsettings.h"
#include "book_database.h"

#include <QList>
#include <QMainWindow>
#include <QModelIndex>

class QLineEdit;
class QLabel;
class QPushButton;
class QProgressDialog;
class QTableView;
class QShowEvent;
class QTimer;
class BookTableModel;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

private slots:
    void createDatabase();
    void updateDatabase();
    void openDatabase();
    void exportSelectedBooks();
    void openSettings();
    void applyFilters();
    void onDatabaseLoadFinished(const QString &errorMessage);

private:
    struct ScanJob {
        QString databasePath;
        QString libraryPath;
        QStringList files;
        QStringList removedRelativePaths;
        int threadCount = 1;
        bool fullRebuild = false;
    };

    void buildUi();
    void retranslateUi();
    void loadSavedDatabase();
    void startDatabaseLoad(const QString &databasePath);
    void applyDatabaseSettings(const QString &databasePath);
    void runIncrementalUpdate(const QString &databasePath, const QString &libraryPath, int threadCount);
    void runScan(const ScanJob &job);
    void updateStatus(const QString &message);
    void updateBooksInViewStatus();
    void toggleSelectedRowsForExport();
    void toggleRowExportByProxyIndex(const QModelIndex &index);
    QString buildExportPath(const BookRecord &record);
    QString sanitizeFileName(const QString &value) const;
    void showEvent(QShowEvent *event) override;

    AppSettings m_settings;
    BookDatabase m_database;
    QString m_lastLibraryDirectory;
    QString m_exportTemplate;
    QString m_pendingDatabasePath;

    QPushButton *m_createDbButton = nullptr;
    QPushButton *m_updateDbButton = nullptr;
    QPushButton *m_openDbButton = nullptr;
    QPushButton *m_exportButton = nullptr;
    QPushButton *m_settingsButton = nullptr;
    QLineEdit *m_titleFilterEdit = nullptr;
    QLineEdit *m_authorFilterEdit = nullptr;
    QLineEdit *m_genreFilterEdit = nullptr;
    QLineEdit *m_languageFilterEdit = nullptr;
    QLineEdit *m_pubYearFromEdit = nullptr;
    QLineEdit *m_pubYearToEdit = nullptr;
    QLineEdit *m_addedYearFromEdit = nullptr;
    QLineEdit *m_addedYearToEdit = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QTableView *m_tableView = nullptr;
    BookTableModel *m_model = nullptr;
    QTimer *m_filterTimer = nullptr;
    QProgressDialog *m_loadingProgressDialog = nullptr;
    bool m_startupLoadTriggered = false;
};
