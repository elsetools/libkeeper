#include "book_table_model.h"

#include "archive_scanner.h"
#include "book_database.h"

#include <QElapsedTimer>
#include <QThread>

// Lives in its own thread; owns a separate SQLite connection (WAL allows concurrent reads).
class BookQueryWorker : public QObject {
    Q_OBJECT
public slots:
    void run(quint64 generation, const QString &databasePath, const BookFilter &filter, int sortColumn,
             Qt::SortOrder order)
    {
        QElapsedTimer timer;
        timer.start();
        QString error;
        if (m_database.databasePath() != databasePath && !m_database.open(databasePath, &error)) {
            emit done(generation, {}, error, timer.elapsed());
            return;
        }
        const QVector<int> ids = m_database.queryBookIds(filter, sortColumn, order, &error);
        emit done(generation, ids, error, timer.elapsed());
    }
    void closeDatabase() { m_database.close(); }

signals:
    void done(quint64 generation, const QVector<int> &ids, const QString &error, qint64 elapsedMs);

private:
    BookDatabase m_database;
};

namespace {

QString yearText(int value)
{
    return value > 0 ? QString::number(value) : QString();
}

QString locationText(const BookRecord &book)
{
    if (book.entryPath.isEmpty()) {
        return book.archivePath;
    }
    return QStringLiteral("%1 :: %2").arg(book.archivePath, ArchiveScanner::displayEntryPath(book.entryPath));
}

} // namespace

BookTableModel::BookTableModel(QObject *parent)
    : QAbstractTableModel(parent)
{
    qRegisterMetaType<BookFilter>();
    qRegisterMetaType<QVector<int>>();
}

BookTableModel::~BookTableModel()
{
    if (m_queryThread) {
        QMetaObject::invokeMethod(m_queryWorker, &BookQueryWorker::closeDatabase, Qt::BlockingQueuedConnection);
        m_queryThread->quit();
        m_queryThread->wait();
    }
}

void BookTableModel::setAsyncDatabasePath(const QString &databasePath)
{
    m_asyncPath = databasePath;
    if (!databasePath.isEmpty() && !m_queryThread) {
        m_queryThread = new QThread(this);
        m_queryWorker = new BookQueryWorker;
        m_queryWorker->moveToThread(m_queryThread);
        connect(m_queryThread, &QThread::finished, m_queryWorker, &QObject::deleteLater);
        connect(this, &BookTableModel::requestQuery, m_queryWorker, &BookQueryWorker::run);
        connect(m_queryWorker, &BookQueryWorker::done, this, &BookTableModel::applyQueryResult);
        m_queryThread->start();
    }
}

void BookTableModel::setGenreFormatter(std::function<QString(const QString &)> formatter)
{
    m_genreFormatter = std::move(formatter);
    if (!m_ids.isEmpty()) {
        emit dataChanged(index(0, BookDatabase::GenreColumn), index(int(m_ids.size()) - 1, BookDatabase::GenreColumn));
    }
}

void BookTableModel::startQuery()
{
    ++m_pendingGeneration;
    emit queryStarted();
    emit requestQuery(m_pendingGeneration, m_database->databasePath(), m_filter, m_sortColumn, m_sortOrder);
}

void BookTableModel::applyQueryResult(quint64 generation, const QVector<int> &ids, const QString &error,
                                      qint64 elapsedMs)
{
    if (generation != m_pendingGeneration) {
        return;  // a newer query is already running
    }
    beginResetModel();
    m_appliedGeneration = generation;
    m_ids = ids;
    m_lastError = error;
    m_pages.clear();
    m_pageLru.clear();
    endResetModel();
    emit queryFinished(int(m_ids.size()), elapsedMs);
}

void BookTableModel::setDatabase(const BookDatabase *database)
{
    m_database = database;
    m_checked.clear();
    refresh();
    emit checkedCountChanged(0);
}

void BookTableModel::setFilter(const BookFilter &filter)
{
    if (filter == m_filter) {
        return;
    }
    m_filter = filter;
    refresh();
}

BookFilter BookTableModel::filter() const
{
    return m_filter;
}

void BookTableModel::setHeaderLabels(const QStringList &labels)
{
    m_headerLabels = labels;
    emit headerDataChanged(Qt::Horizontal, 0, BookDatabase::ColumnCount - 1);
}

void BookTableModel::reloadRows()
{
    m_pages.clear();
    m_pageLru.clear();
    if (!m_ids.isEmpty()) {
        emit dataChanged(index(0, 0), index(int(m_ids.size()) - 1, BookDatabase::ColumnCount - 1));
    }
}

void BookTableModel::refresh()
{
    if (!m_asyncPath.isEmpty() && m_database && m_database->isOpen()) {
        startQuery();
        return;
    }
    if (!m_asyncPath.isEmpty()) {
        ++m_pendingGeneration;  // invalidate in-flight results for the old database
        m_appliedGeneration = m_pendingGeneration;
    }
    beginResetModel();
    m_pages.clear();
    m_pageLru.clear();
    m_lastError.clear();
    m_ids.clear();
    if (m_database && m_database->isOpen()) {
        m_ids = m_database->queryBookIds(m_filter, m_sortColumn, m_sortOrder, &m_lastError);
    }
    endResetModel();
    emit queryFinished(int(m_ids.size()), 0);
}

int BookTableModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_ids.size());
}

int BookTableModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : BookDatabase::ColumnCount;
}

QVariant BookTableModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_ids.size()) {
        return {};
    }

    if (index.column() == BookDatabase::SelectColumn) {
        if (role == Qt::CheckStateRole) {
            return m_checked.contains(m_ids.at(index.row())) ? Qt::Checked : Qt::Unchecked;
        }
        return {};
    }

    if (role != Qt::DisplayRole && role != Qt::ToolTipRole && role != Qt::TextAlignmentRole) {
        return {};
    }

    if (role == Qt::TextAlignmentRole) {
        if (index.column() == BookDatabase::YearPublicationColumn || index.column() == BookDatabase::YearAddedColumn) {
            return int(Qt::AlignRight | Qt::AlignVCenter);
        }
        if (index.column() == BookDatabase::ReadColumn) {
            return int(Qt::AlignCenter);
        }
        return {};
    }

    const BookRecord *book = recordAt(index.row());
    if (!book) {
        return {};
    }

    switch (index.column()) {
    case BookDatabase::TitleColumn:
        if (role == Qt::ToolTipRole) {
            QStringList lines{book->title};
            if (!book->series.isEmpty()) {
                lines << (book->seriesNumber > 0 ? QStringLiteral("[%1 #%2]").arg(book->series).arg(book->seriesNumber)
                                                 : QStringLiteral("[%1]").arg(book->series));
            }
            if (!book->annotation.isEmpty()) {
                lines << QString() << book->annotation.left(800);
            }
            return lines.join(QLatin1Char('\n'));
        }
        // Old scans used "<archive>.zip\x1f<name>" as the fallback title of untitled books.
        return book->title.contains(QChar(0x1f)) ? QString(book->title).replace(QChar(0x1f), QStringLiteral(" › "))
                                                 : book->title;
    case BookDatabase::AuthorColumn:
        return book->author;
    case BookDatabase::GenreColumn:
        return m_genreFormatter ? m_genreFormatter(book->genre) : book->genre;
    case BookDatabase::YearPublicationColumn:
        return yearText(book->yearOfPublication);
    case BookDatabase::YearAddedColumn:
        return book->addedDate.isEmpty() ? yearText(book->yearAddedToLibrary) : book->addedDate;
    case BookDatabase::RatingColumn: {
        // Own rating; the Librusec rating (hollow stars) when there is none.
        if (role == Qt::ToolTipRole) {
            return book->libRate > 0 ? QStringLiteral("lib.rus.ec: %1/5").arg(book->libRate) : QVariant();
        }
        if (book->userRating > 0) {
            return QString(book->userRating, QChar(0x2605));
        }
        return book->libRate > 0 ? QString(book->libRate, QChar(0x2606)) : QString();
    }
    case BookDatabase::ReadColumn:
        return book->userRead ? QString(QChar(0x2713)) : QString();
    case BookDatabase::LanguageColumn:
        return book->language;
    case BookDatabase::LocationColumn:
        return locationText(*book);
    default:
        return {};
    }
}

bool BookTableModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.column() != BookDatabase::SelectColumn || role != Qt::CheckStateRole) {
        return false;
    }
    setChecked({index.row()}, value.toInt() == Qt::Checked);
    return true;
}

QVariant BookTableModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < m_headerLabels.size()) {
        return m_headerLabels.at(section);
    }
    return QAbstractTableModel::headerData(section, orientation, role);
}

Qt::ItemFlags BookTableModel::flags(const QModelIndex &index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    Qt::ItemFlags result = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() == BookDatabase::SelectColumn) {
        result |= Qt::ItemIsUserCheckable;
    }
    return result;
}

void BookTableModel::sort(int column, Qt::SortOrder order)
{
    if (column == BookDatabase::SelectColumn) {
        column = BookDatabase::AuthorColumn;
    }
    if (column == m_sortColumn && order == m_sortOrder) {
        return;
    }
    m_sortColumn = column;
    m_sortOrder = order;
    refresh();
}

int BookTableModel::bookIdAt(int row) const
{
    return row >= 0 && row < m_ids.size() ? m_ids.at(row) : -1;
}

BookRecord BookTableModel::bookAt(int row) const
{
    const BookRecord *record = recordAt(row);
    return record ? *record : BookRecord{};
}

QSet<int> BookTableModel::checkedIds() const
{
    return m_checked;
}

int BookTableModel::checkedCount() const
{
    return m_checked.size();
}

void BookTableModel::setChecked(const QList<int> &rows, bool checked)
{
    for (int row : rows) {
        const int id = bookIdAt(row);
        if (id < 0) {
            continue;
        }
        if (checked) {
            m_checked.insert(id);
        } else {
            m_checked.remove(id);
        }
    }
    notifyCheckColumnChanged();
}

void BookTableModel::toggleRows(const QList<int> &rows)
{
    bool allChecked = true;
    for (int row : rows) {
        const int id = bookIdAt(row);
        if (id >= 0 && !m_checked.contains(id)) {
            allChecked = false;
            break;
        }
    }
    setChecked(rows, !allChecked);
}

void BookTableModel::uncheckIds(const QSet<int> &ids)
{
    m_checked.subtract(ids);
    notifyCheckColumnChanged();
}

void BookTableModel::clearChecks()
{
    m_checked.clear();
    notifyCheckColumnChanged();
}

QString BookTableModel::lastError() const
{
    return m_lastError;
}

int BookTableModel::cachedRowCount() const
{
    int count = 0;
    for (const auto &page : m_pages) {
        count += page.size();
    }
    return count;
}

const BookRecord *BookTableModel::recordAt(int row) const
{
    if (row < 0 || row >= m_ids.size()) {
        return nullptr;
    }
    const int page = row / kPageSize;
    if (!m_pages.contains(page)) {
        loadPage(page);
        // Prefetch the following page so the next scroll step is already in memory.
        if ((page + 1) * kPageSize < m_ids.size() && !m_pages.contains(page + 1)) {
            loadPage(page + 1);
        }
        touchPage(page);
    } else if (m_pageLru.isEmpty() || m_pageLru.constLast() != page) {
        touchPage(page);
    }

    const auto it = m_pages.constFind(page);
    if (it == m_pages.constEnd()) {
        return nullptr;
    }
    const int offset = row - page * kPageSize;
    return offset < it->size() ? &it->at(offset) : nullptr;
}

void BookTableModel::loadPage(int page) const
{
    if (!m_database) {
        return;
    }
    const int start = page * kPageSize;
    const int count = qMin(kPageSize, int(m_ids.size()) - start);
    if (count <= 0) {
        return;
    }

    const QVector<int> pageIds = m_ids.mid(start, count);
    const QHash<int, BookRecord> loaded = m_database->loadBooksByIds(pageIds, &m_lastError);

    QVector<BookRecord> rows;
    rows.reserve(count);
    for (int id : pageIds) {
        // A missing id (row deleted underneath us) yields an empty row instead of a crash.
        rows.push_back(loaded.value(id));
    }
    m_pages.insert(page, rows);
    touchPage(page);

    while (m_pageLru.size() > kMaxCachedPages) {
        m_pages.remove(m_pageLru.takeFirst());
    }
}

void BookTableModel::touchPage(int page) const
{
    m_pageLru.removeOne(page);
    m_pageLru.append(page);
}

void BookTableModel::notifyCheckColumnChanged()
{
    if (!m_ids.isEmpty()) {
        // Views only repaint the visible part, so a full-column range is cheap.
        emit dataChanged(index(0, BookDatabase::SelectColumn),
                         index(int(m_ids.size()) - 1, BookDatabase::SelectColumn),
                         {Qt::CheckStateRole});
    }
    emit checkedCountChanged(m_checked.size());
}

#include "book_table_model.moc"
