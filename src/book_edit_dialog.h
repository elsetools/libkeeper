#pragma once

#include "book_types.h"
#include "text_catalog.h"

#include <QDialog>

class QLineEdit;
class QSpinBox;

// Edits title/authors/genres/series/number/language/year of one book, or of several books
// at once (then empty fields mean "keep").
class BookEditDialog : public QDialog {
    Q_OBJECT

public:
    BookEditDialog(const QList<BookRecord> &books, AppLanguage language, QWidget *parent = nullptr);
    BookEdit edit() const;  // only the fields the user changed

private:
    QList<BookRecord> m_books;
    QLineEdit *m_title = nullptr;
    QLineEdit *m_authors = nullptr;
    QLineEdit *m_genres = nullptr;
    QLineEdit *m_series = nullptr;
    QSpinBox *m_number = nullptr;
    QLineEdit *m_language = nullptr;
    QSpinBox *m_year = nullptr;
};
