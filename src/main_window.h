#pragma once

#include "appsettings.h"
#include "book_database.h"
#include "books_filter_proxy_model.h"

#include <QList>
#include <QMainWindow>
#include <QModelIndex>

class QLineEdit;
class QLabel;
class QPushButton;
class QStandardItemModel;
class QProgressDialog;
class QTableView;
class QAbstractItemModel;
class QShowEvent;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

private slots:
    void createDatabase();
    void openDatabase();
    void exportSelectedBooks();
    void openSettings();
    void applyFilters();
    void onDatabaseLoadFinished(const QList<BookRecord> &books, const QString &errorMessage);

private:
    enum BookRoles {
        ArchivePathRole = Qt::UserRole + 1,
        EntryPathRole,
        TitleRole,
        AuthorRole,
        GenreRole,
        YearPublicationRole,
        YearAddedRole,
        SeriesRole,
    };

    void buildUi();
    void retranslateUi();
    void loadSavedDatabase();
    void populateBooksTable(const QList<BookRecord> &books);
    void populateBooksTable();
    void updateStatus(const QString &message);
    void updateBooksInViewStatus();
    void updateOpenDatabaseStatus(const QString &databasePath);
    void toggleSelectedRowsForExport();
    void toggleRowExportByProxyIndex(const QModelIndex &proxyIndex);
    QString buildExportPath(const BookRecord &record);
    QString sanitizeFileName(const QString &value) const;
    void showEvent(QShowEvent *event) override;

    AppSettings m_settings;
    BookDatabase m_database;
    QString m_lastLibraryDirectory;
    QString m_exportTemplate;

    QPushButton *m_createDbButton = nullptr;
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
    QTableView *m_tableView = nullptr;
    QStandardItemModel *m_model = nullptr;
    BooksFilterProxyModel *m_proxyModel = nullptr;
    QProgressDialog *m_loadingProgressDialog = nullptr;
    bool m_startupLoadTriggered = false;
};
