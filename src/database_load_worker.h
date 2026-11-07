#pragma once

#include <QObject>
#include <QString>
#include <QList>

#include "book_types.h"

class BookDatabase;

class DatabaseLoadWorker : public QObject {
    Q_OBJECT

public:
    explicit DatabaseLoadWorker(const QString &databasePath, QObject *parent = nullptr);

public slots:
    void start();

signals:
    void progressUpdated(int loadedRows, int totalRows);
    void loadFinished(const QList<BookRecord> &books, const QString &errorMessage);

private:
    QString m_databasePath;
};
