#pragma once

#include "book_types.h"

#include <QAbstractTableModel>
#include <QHash>
#include <QList>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <functional>

class QThread;
class BookQueryWorker;

class BookDatabase;

// Table model that keeps only the ordered list of matching book ids in memory
// (4 bytes per row). Row data is fetched from SQLite in pages of kPageSize rows
// on demand; at most kMaxCachedPages pages are cached (LRU), and the page after
// the requested one is prefetched so scrolling down stays smooth.
// Filtering and sorting are done by SQL using the indexed *_lc search columns.
class BookTableModel : public QAbstractTableModel {
    Q_OBJECT

public:
    static constexpr int kPageSize = 100;
    static constexpr int kMaxCachedPages = 8;

    explicit BookTableModel(QObject *parent = nullptr);

    void setDatabase(const BookDatabase *database);  // also clears check marks
    void setFilter(const BookFilter &filter);
    BookFilter filter() const;
    void setHeaderLabels(const QStringList &labels);
    void refresh();  // re-runs the id query, keeps check marks
    // Drops cached rows (e.g. after a rating change) without re-running the id query.
    void reloadRows();

    // Run filter/sort queries on a background thread with its own connection to
    // `databasePath` (empty = synchronous on the caller's connection, used by tests).
    void setAsyncDatabasePath(const QString &databasePath);
    bool isQueryRunning() const { return m_pendingGeneration != m_appliedGeneration; }
    // Formats the stored genre string (codes) for display, e.g. translated names.
    void setGenreFormatter(std::function<QString(const QString &)> formatter);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

    int bookIdAt(int row) const;
    BookRecord bookAt(int row) const;

    // Check marks are kept per book id, so they survive filtering and sorting.
    QSet<int> checkedIds() const;
    int checkedCount() const;
    void setChecked(const QList<int> &rows, bool checked);
    void toggleRows(const QList<int> &rows);  // all checked → uncheck, otherwise check all
    void uncheckIds(const QSet<int> &ids);
    void clearChecks();

    QString lastError() const;
    int cachedRowCount() const;  // for tests/diagnostics

signals:
    void checkedCountChanged(int count);
    void queryStarted();
    void queryFinished(int rowCount, qint64 elapsedMs);
    void requestQuery(quint64 generation, const QString &databasePath, const BookFilter &filter, int sortColumn,
                      Qt::SortOrder order);

private:
    void startQuery();
    void applyQueryResult(quint64 generation, const QVector<int> &ids, const QString &error, qint64 elapsedMs);
    const BookRecord *recordAt(int row) const;
    void loadPage(int page) const;
    void touchPage(int page) const;
    void notifyCheckColumnChanged();

    const BookDatabase *m_database = nullptr;
    BookFilter m_filter;
    int m_sortColumn = 2;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
    QVector<int> m_ids;
    QSet<int> m_checked;
    QStringList m_headerLabels;

    mutable QHash<int, QVector<BookRecord>> m_pages;
    mutable QList<int> m_pageLru;  // most recent at the back
    mutable QString m_lastError;

    QString m_asyncPath;
    QThread *m_queryThread = nullptr;
    BookQueryWorker *m_queryWorker = nullptr;
    quint64 m_pendingGeneration = 0;
    quint64 m_appliedGeneration = 0;
    std::function<QString(const QString &)> m_genreFormatter;

public:
    ~BookTableModel() override;
};
