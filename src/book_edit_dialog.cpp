#include "book_edit_dialog.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {
QStringList splitNames(const QString &text)
{
    QStringList result;
    for (const QString &part : text.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        if (!part.trimmed().isEmpty()) {
            result << part.trimmed();
        }
    }
    return result;
}
} // namespace

BookEditDialog::BookEditDialog(const QList<BookRecord> &books, AppLanguage language, QWidget *parent)
    : QDialog(parent)
    , m_books(books)
{
    const auto t = [language](const char *key) { return Strings::text(QString::fromLatin1(key), language); };
    const bool single = books.size() == 1;
    setWindowTitle(single ? t("edit.title_one") : t("edit.title_many").arg(books.size()));
    setMinimumWidth(560);

    auto *layout = new QVBoxLayout(this);
    if (!single) {
        auto *hint = new QLabel(t("edit.many_hint"), this);
        hint->setWordWrap(true);
        layout->addWidget(hint);
    }
    auto *form = new QFormLayout;
    m_title = new QLineEdit(this);
    m_authors = new QLineEdit(this);
    m_authors->setToolTip(t("edit.list_hint"));
    m_genres = new QLineEdit(this);
    m_genres->setToolTip(t("edit.list_hint"));
    m_series = new QLineEdit(this);
    m_number = new QSpinBox(this);
    m_number->setRange(0, 100000);
    m_number->setSpecialValueText(single ? QStringLiteral("—") : t("edit.keep"));
    m_language = new QLineEdit(this);
    m_year = new QSpinBox(this);
    m_year->setRange(0, 9999);
    m_year->setSpecialValueText(single ? QStringLiteral("—") : t("edit.keep"));
    if (single) {
        const BookRecord &book = books.first();
        m_title->setText(book.title);
        m_authors->setText(book.authors.isEmpty() ? book.author : book.authors.join(QStringLiteral(", ")));
        m_genres->setText(book.genres.isEmpty() ? book.genre : book.genres.join(QStringLiteral(", ")));
        m_series->setText(book.series);
        m_number->setValue(book.seriesNumber);
        m_language->setText(book.language);
        m_year->setValue(book.yearOfPublication);
    } else {
        for (QLineEdit *edit : {m_title, m_authors, m_genres, m_series, m_language}) {
            edit->setPlaceholderText(t("edit.keep"));
        }
    }
    form->addRow(t("table.title"), m_title);
    form->addRow(t("table.author"), m_authors);
    form->addRow(t("edit.genre_codes"), m_genres);
    form->addRow(t("details.series"), m_series);
    form->addRow(t("edit.series_number"), m_number);
    form->addRow(t("table.language"), m_language);
    form->addRow(t("table.year_publication"), m_year);
    layout->addLayout(form);
    auto *note = new QLabel(t("edit.note"), this);
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

BookEdit BookEditDialog::edit() const
{
    BookEdit edit;
    if (m_books.size() == 1) {
        const BookRecord &book = m_books.first();
        const QStringList authors = splitNames(m_authors->text());
        const QStringList genres = splitNames(m_genres->text());
        if (m_title->text().trimmed() != book.title && !m_title->text().trimmed().isEmpty()) {
            edit.title = m_title->text().trimmed();
        }
        if (authors != (book.authors.isEmpty() ? splitNames(book.author) : book.authors)) {
            edit.authors = authors;
        }
        if (genres != (book.genres.isEmpty() ? splitNames(book.genre) : book.genres)) {
            edit.genres = genres;
        }
        if (m_series->text().trimmed() != book.series) {
            edit.series = m_series->text().trimmed();
        }
        if (m_number->value() != book.seriesNumber) {
            edit.seriesNumber = m_number->value();
        }
        if (m_language->text().trimmed() != book.language) {
            edit.language = m_language->text().trimmed();
        }
        if (m_year->value() != book.yearOfPublication) {
            edit.year = m_year->value();
        }
        return edit;
    }
    if (!m_title->text().trimmed().isEmpty()) {
        edit.title = m_title->text().trimmed();
    }
    if (!m_authors->text().trimmed().isEmpty()) {
        edit.authors = splitNames(m_authors->text());
    }
    if (!m_genres->text().trimmed().isEmpty()) {
        edit.genres = splitNames(m_genres->text());
    }
    if (!m_series->text().trimmed().isEmpty()) {
        edit.series = m_series->text().trimmed();
    }
    if (m_number->value() > 0) {
        edit.seriesNumber = m_number->value();
    }
    if (!m_language->text().trimmed().isEmpty()) {
        edit.language = m_language->text().trimmed();
    }
    if (m_year->value() > 0) {
        edit.year = m_year->value();
    }
    return edit;
}
