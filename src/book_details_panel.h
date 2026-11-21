#pragma once

#include "appsettings.h"
#include "book_types.h"

#include <QWidget>

class BookDatabase;
class QCheckBox;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTextBrowser;
class QToolButton;

// Right-hand panel: cover, details, annotation and the user's data for the current book.
class BookDetailsPanel : public QWidget {
    Q_OBJECT

public:
    BookDetailsPanel(const AppSettings &settings, QWidget *parent = nullptr);

    void setDatabase(BookDatabase *database);
    void showBook(const BookRecord &record);
    // Shown with the next showBook(): the row's collection ("" = only one is open) and every
    // file of a multi-format book (links that open that format).
    void setCollectionName(const QString &name) { m_collectionName = name; }
    void setFormats(const QList<BookRecord> &formats) { m_formats = formats; }
    // Other collections with the same book ("Librusec (fb2)"), shown as plain text.
    void setAlsoIn(const QString &text) { m_alsoIn = text; }
    // Full-text search hits in this book (HTML: page + snippet lines), "" = none.
    void setTextHits(const QString &html) { m_textHits = html; }
    // Genres suggested for a book without one: (code, display name, why). A click applies it.
    struct Suggestion {
        QString code;
        QString name;
        QString reason;
    };
    void setGenreSuggestions(const QList<Suggestion> &suggestions) { m_suggestions = suggestions; }
    void clear();
    void retranslate();
    QString currentBookKey() const { return m_record.bookKey; }

signals:
    void userDataChanged();  // rating/read/groups changed: the table should refresh
    void openRequested();
    void openFormatRequested(const BookRecord &file);  // one file of a multi-format book
    void editRequested();
    void applyGenreRequested(const QString &code);

private:
    QString t(const char *key) const;
    void loadCover();
    void refreshUserData();
    void setRating(int rating);
    void saveReview();

    const AppSettings &m_settings;
    BookDatabase *m_database = nullptr;
    BookRecord m_record;
    QString m_collectionName;
    QList<BookRecord> m_formats;
    QString m_alsoIn;
    QString m_textHits;
    QList<Suggestion> m_suggestions;
    quint64 m_coverGeneration = 0;

    QLabel *m_cover = nullptr;
    QLabel *m_title = nullptr;
    QLabel *m_info = nullptr;
    QTextBrowser *m_annotation = nullptr;
    QLabel *m_ratingLabel = nullptr;
    QList<QToolButton *> m_stars;
    QCheckBox *m_readCheck = nullptr;
    QLabel *m_groupsLabel = nullptr;
    QListWidget *m_groups = nullptr;
    QLabel *m_reviewLabel = nullptr;
    QPlainTextEdit *m_review = nullptr;
    QPushButton *m_saveReview = nullptr;
    QPushButton *m_openButton = nullptr;
    QPushButton *m_editButton = nullptr;
    bool m_updating = false;
};
