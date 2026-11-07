#pragma once

#include <QSortFilterProxyModel>

class BooksFilterProxyModel : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit BooksFilterProxyModel(QObject *parent = nullptr);

    void setTitleFilter(const QString &value);
    void setAuthorFilter(const QString &value);
    void setGenreFilter(const QString &value);
    void setLanguageFilter(const QString &value);
    void setPublicationYearFromFilter(const QString &value);
    void setPublicationYearToFilter(const QString &value);
    void setAddedYearFromFilter(const QString &value);
    void setAddedYearToFilter(const QString &value);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;

private:
    QString m_titleFilter;
    QString m_authorFilter;
    QString m_genreFilter;
    QString m_languageFilter;
    QString m_publicationYearFromFilter;
    QString m_publicationYearToFilter;
    QString m_addedYearFromFilter;
    QString m_addedYearToFilter;
};
