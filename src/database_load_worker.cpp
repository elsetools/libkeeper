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
            QString lastStage;
            const bool ok = database.migrate(&errorMessage, [&](const QString &stage, int processed, int total) {
                // At most once per second, plus every stage change.
                if (stage != lastStage || processed >= total || timer.hasExpired(1000)) {
                    emit progressUpdated(stage, processed, total);
                    timer.restart();
                    lastStage = stage;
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
