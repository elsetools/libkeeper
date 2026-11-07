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
    QString errorMessage;
    {
        BookDatabase database;
        if (!database.open(m_databasePath, &errorMessage)) {
            emit loadFinished(errorMessage);
            return;
        }

        if (database.needsMigration()) {
            QElapsedTimer timer;
            timer.start();
            bool first = true;
            const bool ok = database.migrate(&errorMessage, [&](int processed, int total) {
                // Progress at most once per second (plus the first and last update).
                if (first || processed >= total || timer.hasExpired(1000)) {
                    emit progressUpdated(processed, total);
                    timer.restart();
                    first = false;
                }
            });
            if (!ok) {
                emit loadFinished(errorMessage);
                return;
            }
        }
    }  // connection closed before the GUI thread opens its own
    emit loadFinished(QString());
}
