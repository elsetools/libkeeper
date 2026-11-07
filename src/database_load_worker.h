#pragma once

#include <QObject>
#include <QString>

// Opens a database in a background thread and runs pending post-processing (schema
// migration, search columns, indexes, full-text index, duplicate marks) with progress.
// Rows are not loaded here: the table model fetches them on demand.
class DatabaseLoadWorker : public QObject {
    Q_OBJECT

public:
    explicit DatabaseLoadWorker(const QString &databasePath, QObject *parent = nullptr);

public slots:
    void start();

signals:
    void progressUpdated(const QString &stage, int processed, int total);
    void loadFinished(const QString &errorMessage);

private:
    QString m_databasePath;
};
