#include "books_filter_proxy_model.h"

#include <QAbstractItemModel>

BooksFilterProxyModel::BooksFilterProxyModel(QObject *parent)
    : QSortFilterProxyModel(parent)
{
}

void BooksFilterProxyModel::setTitleFilter(const QString &value)
{
    m_titleFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setAuthorFilter(const QString &value)
{
    m_authorFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setGenreFilter(const QString &value)
{
    m_genreFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setLanguageFilter(const QString &value)
{
    m_languageFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setPublicationYearFromFilter(const QString &value)
{
    m_publicationYearFromFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setPublicationYearToFilter(const QString &value)
{
    m_publicationYearToFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setAddedYearFromFilter(const QString &value)
{
    m_addedYearFromFilter = value;
    invalidateFilter();
}

void BooksFilterProxyModel::setAddedYearToFilter(const QString &value)
{
    m_addedYearToFilter = value;
    invalidateFilter();
}

bool BooksFilterProxyModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const
{
    const auto matches = [this, sourceRow, &sourceParent](int column, const QString &needle) {
        if (needle.isEmpty()) {
            return true;
        }
        const QModelIndex index = sourceModel()->index(sourceRow, column, sourceParent);
        const QString haystack = sourceModel()->data(index).toString();
        return haystack.contains(needle, Qt::CaseInsensitive);
    };

    const auto matchesYearRange = [this, sourceRow, &sourceParent](int column,
                                                                  const QString &fromText,
                                                                  const QString &toText) {
        const QModelIndex index = sourceModel()->index(sourceRow, column, sourceParent);
        const int value = sourceModel()->data(index).toInt();

        bool ok = false;
        int from = 0;
        if (!fromText.trimmed().isEmpty()) {
            from = fromText.toInt(&ok);
            if (!ok) {
                return true;
            }
            if (value < from) {
                return false;
            }
        }

        if (!toText.trimmed().isEmpty()) {
            const int to = toText.toInt(&ok);
            if (!ok) {
                return true;
            }
            if (value > to) {
                return false;
            }
        }
        return true;
    };

    return matches(1, m_titleFilter) && matches(2, m_authorFilter) && matches(3, m_genreFilter)
        && matches(6, m_languageFilter)
        && matchesYearRange(4, m_publicationYearFromFilter, m_publicationYearToFilter)
        && matchesYearRange(5, m_addedYearFromFilter, m_addedYearToFilter);
}
