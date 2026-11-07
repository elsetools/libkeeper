#pragma once

#include <QObject>
#include <QString>

// Opens a database in a background thread and runs the one-time schema/data
// migration (search columns + browse indexes) with progress reporting.
// Rows are no longer loaded here: the table model fetches them on demand.
class DatabaseLoadWorker : public QObject {
    Q_OBJECT

public:
    explicit DatabaseLoadWorker(const QString &databasePath, QObject *parent = nullptr);

public slots:
    void start();

signals:
    void progressUpdated(int processedRows, int totalRows);
    void loadFinished(const QString &errorMessage);

private:
    QString m_databasePath;
};
