#include "database_load_worker.h"

#include "book_database.h"

#include <QElapsedTimer>

DatabaseLoadWorker::DatabaseLoadWorker(const QString &databasePath, QObject *parent)
    : QObject(parent)
    , m_databasePath(databasePath)
{
}

void DatabaseLoadWorker::start()
{
    BookDatabase database;
    QString errorMessage;
    if (!database.open(m_databasePath, &errorMessage)) {
        emit loadFinished({}, errorMessage);
        return;
    }

    int totalRows = -1;
    QElapsedTimer timer;
    timer.start();
    int lastEmitted = -1;
    int lastLoaded = 0;
    const QList<BookRecord> books = database.loadBooks(
        &errorMessage,
        [this, &timer, &totalRows, &lastEmitted, &lastLoaded](int loadedRows, int rows) {
            lastLoaded = loadedRows;
            totalRows = rows;
            const bool isLastRow = (rows > 0 && loadedRows >= rows);
            if (lastEmitted < 0 || isLastRow || timer.hasExpired(1000)) {
                emit progressUpdated(loadedRows, rows);
                lastEmitted = loadedRows;
                timer.restart();
            }
        });

    if (!errorMessage.isEmpty()) {
        emit loadFinished({}, errorMessage);
        return;
    }

    if (lastEmitted != totalRows) {
        emit progressUpdated(lastLoaded, qMax(0, totalRows));
    }
    emit loadFinished(books, QString());
}
