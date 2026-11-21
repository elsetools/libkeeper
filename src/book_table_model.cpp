#include "book_table_model.h"

#include "archive_scanner.h"
#include "book_database.h"

#include <QElapsedTimer>
#include <QThread>

namespace {

// SQLite ORDER BY semantics for merging: NULL < numbers < text (BINARY).
int compareSqlValues(const QVariant &a, const QVariant &b)
{
    const bool aNull = a.isNull(), bNull = b.isNull();
    if (aNull || bNull) {
        return aNull == bNull ? 0 : (aNull ? -1 : 1);
    }
    const bool aText = a.typeId() == QMetaType::QString, bText = b.typeId() == QMetaType::QString;
    if (aText != bText) {
        return aText ? 1 : -1;
    }
    if (aText) {
        return a.toString().compare(b.toString());
    }
    const double x = a.toDouble(), y = b.toDouble();
    return x < y ? -1 : (x > y ? 1 : 0);
}

QVector<int> queryOne(BookDatabase &database, const BookFilter &filter, int sortColumn, Qt::SortOrder order,
                      QString *error, QVector<QVariantList> *keys)
{
    // The Collection column: each collection in its author order, collections one after another.
    const int column = sortColumn == BookDatabase::CollectionColumn ? int(BookDatabase::AuthorColumn) : sortColumn;
    return database.queryBookIds(filter, column, sortColumn == BookDatabase::CollectionColumn ? Qt::AscendingOrder : order,
                                 error, keys);
}

// Several sorted result lists → one, by the ORDER BY values (ties: collection, then position).
QVector<int> mergeSorted(const QList<QVector<int>> &ids, const QList<QVector<QVariantList>> &keys, int sortColumn,
                         Qt::SortOrder order)
{
    struct Entry {
        int slot;
        int position;
    };
    QVector<Entry> entries;
    qsizetype total = 0;
    for (const auto &list : ids) {
        total += list.size();
    }
    entries.reserve(total);
    for (int slot = 0; slot < ids.size(); ++slot) {
        for (int i = 0; i < ids[slot].size(); ++i) {
            entries.push_back({slot, i});
        }
    }
    const bool byCollection = sortColumn == BookDatabase::CollectionColumn;
    const bool descending = order == Qt::DescendingOrder;
    std::stable_sort(entries.begin(), entries.end(), [&](const Entry &a, const Entry &b) {
        if (a.slot == b.slot) {
            return a.position < b.position;  // already in order
        }
        if (byCollection) {
            return descending ? a.slot > b.slot : a.slot < b.slot;
        }
        const QVariantList &ka = keys[a.slot][a.position];
        const QVariantList &kb = keys[b.slot][b.position];
        for (int i = 0; i < qMin(ka.size(), kb.size()); ++i) {
            const int c = compareSqlValues(ka[i], kb[i]);
            if (c != 0) {
                return descending ? c > 0 : c < 0;
            }
        }
        return a.slot < b.slot;
    });
    QVector<int> merged;
    merged.reserve(total);
    for (const Entry &entry : std::as_const(entries)) {
        merged.push_back(BookTableModel::globalId(entry.slot, ids[entry.slot][entry.position]));
    }
    return merged;
}

} // namespace

// Lives in its own thread; owns separate SQLite connections (WAL allows concurrent reads).
class BookQueryWorker : public QObject {
    Q_OBJECT
public slots:
    void run(quint64 generation, const QStringList &databasePaths, const QList<BookFilter> &filters, int sortColumn,
             Qt::SortOrder order)
    {
        QElapsedTimer timer;
        timer.start();
        QString error;
        // Keep connections to the collections still shown, close the others.
        for (auto it = m_databases.begin(); it != m_databases.end();) {
            if (!databasePaths.contains(it.key())) {
                it = m_databases.erase(it);
            } else {
                ++it;
            }
        }
        QList<QVector<int>> ids;
        QList<QVector<QVariantList>> keys;
        const bool merge = databasePaths.size() > 1;
        for (int slot = 0; slot < databasePaths.size(); ++slot) {
            auto &database = m_databases[databasePaths[slot]];
            if (!database) {
                database = std::make_shared<BookDatabase>();
            }
            QString slotError;
            if (!database->isOpen() && !database->open(databasePaths[slot], &slotError)) {
                m_databases.remove(databasePaths[slot]);
                error = slotError;
                ids << QVector<int>();
                keys << QVector<QVariantList>();
                continue;
            }
            QVector<QVariantList> slotKeys;
            ids << queryOne(*database, filters.value(slot), sortColumn, order, &slotError,
                            merge && sortColumn != BookDatabase::CollectionColumn ? &slotKeys : nullptr);
            keys << slotKeys;
            if (!slotError.isEmpty()) {
                error = slotError;
            }
        }
        emit done(generation, merge ? mergeSorted(ids, keys, sortColumn, order) : ids.value(0), error,
                  timer.elapsed());
    }
    void closeDatabase() { m_databases.clear(); }

signals:
    void done(quint64 generation, const QVector<int> &ids, const QString &error, qint64 elapsedMs);

private:
    QHash<QString, std::shared_ptr<BookDatabase>> m_databases;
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
    qRegisterMetaType<QList<BookFilter>>();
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
    QStringList paths{m_database->databasePath()};
    QList<BookFilter> filters{m_filterAdjuster ? m_filterAdjuster(0, m_filter) : m_filter};
    for (int i = 0; i < m_extra.size(); ++i) {
        paths << m_extra[i].path;
        filters << (m_filterAdjuster ? m_filterAdjuster(i + 1, m_filter) : m_filter);
    }
    emit requestQuery(m_pendingGeneration, paths, filters, m_sortColumn, m_sortOrder);
}

void BookTableModel::setExtraSources(const QList<Source> &sources)
{
    m_extra = sources.mid(0, kMaxSlots - 1);
    // Check marks of collections that are gone (or moved to another slot) are dropped.
    for (auto it = m_checked.begin(); it != m_checked.end();) {
        it = slotOf(*it) > 0 ? m_checked.erase(it) : std::next(it);
    }
    refresh();
    emit checkedCountChanged(int(m_checked.size()));
}

const BookDatabase *BookTableModel::databaseAt(int slot) const
{
    if (slot == 0) {
        return m_database;
    }
    return slot > 0 && slot <= m_extra.size() ? m_extra[slot - 1].database : nullptr;
}

QString BookTableModel::sourceName(int slot) const
{
    return slot == 0 ? m_activeName : (slot <= m_extra.size() ? m_extra[slot - 1].name : QString());
}

void BookTableModel::setFilterAdjuster(std::function<BookFilter(int, const BookFilter &)> adjuster)
{
    m_filterAdjuster = std::move(adjuster);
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
        if (m_extra.isEmpty()) {
            m_ids = queryOne(const_cast<BookDatabase &>(*m_database),
                             m_filterAdjuster ? m_filterAdjuster(0, m_filter) : m_filter, m_sortColumn, m_sortOrder,
                             &m_lastError, nullptr);
        } else {
            QList<QVector<int>> ids;
            QList<QVector<QVariantList>> keys;
            for (int slot = 0; slot < sourceCount(); ++slot) {
                const BookDatabase *database = databaseAt(slot);
                QVector<QVariantList> slotKeys;
                ids << (database && database->isOpen()
                            ? queryOne(const_cast<BookDatabase &>(*database),
                                       m_filterAdjuster ? m_filterAdjuster(slot, m_filter) : m_filter, m_sortColumn,
                                       m_sortOrder, &m_lastError, &slotKeys)
                            : QVector<int>());
                keys << slotKeys;
            }
            m_ids = mergeSorted(ids, keys, m_sortColumn, m_sortOrder);
        }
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
    case BookDatabase::FormatColumn:
        if (role == Qt::ToolTipRole && book->pageCount > 0) {
            return QString::number(book->pageCount);
        }
        return book->formats.isEmpty() ? book->format : QString(book->formats).replace(QLatin1Char(','), QStringLiteral(", "));
    case BookDatabase::CollectionColumn:
        return sourceName(book->collection);
    case BookDatabase::OpenedColumn:
        return book->openedAt.left(16).replace(QLatin1Char('T'), QLatin1Char(' '));
    case BookDatabase::AlsoInColumn:
        return m_alsoInProvider ? m_alsoInProvider(*book) : QString();
    default:
        return {};
    }
}

void BookTableModel::setAlsoInProvider(std::function<QString(const BookRecord &)> provider)
{
    m_alsoInProvider = std::move(provider);
    refreshDisplayedValues();
}

void BookTableModel::refreshDisplayedValues()
{
    if (!m_ids.isEmpty()) {
        emit dataChanged(index(0, 0), index(int(m_ids.size()) - 1, BookDatabase::ColumnCount - 1));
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
    QHash<int, QVector<int>> idsBySlot;
    for (int id : pageIds) {
        idsBySlot[slotOf(id)].push_back(localId(id));
    }
    QHash<int, QHash<int, BookRecord>> loaded;
    for (auto it = idsBySlot.cbegin(); it != idsBySlot.cend(); ++it) {
        const BookDatabase *database = databaseAt(it.key());
        if (database) {
            loaded.insert(it.key(), database->loadBooksByIds(it.value(), &m_lastError));
        }
    }

    QVector<BookRecord> rows;
    rows.reserve(count);
    for (int id : pageIds) {
        // A missing id (row deleted underneath us) yields an empty row instead of a crash.
        BookRecord record = loaded.value(slotOf(id)).value(localId(id));
        record.collection = slotOf(id);
        rows.push_back(std::move(record));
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
