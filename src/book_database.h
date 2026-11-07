#pragma once

#include "book_types.h"

#include <QList>
#include <QSqlDatabase>
#include <QString>
#include <functional>

class BookDatabase {
public:
    BookDatabase();
    ~BookDatabase();

    bool open(const QString &databasePath, QString *errorMessage);
    bool replaceBooks(const QList<BookRecord> &books,
                      const QList<ScannedArchiveRecord> &scannedArchives,
                      bool fullRebuild,
                      const QString &libraryPath,
                      QString *errorMessage);
    QList<BookRecord> loadBooks(QString *errorMessage,
                               const std::function<void(int, int)> &progressCallback = nullptr) const;
    QStringList notFullyScannedArchives() const;
    QString databasePath() const;
    QStringList archivePathOptions() const;
    bool setDatabaseSetting(const QString &key, const QString &value, QString *errorMessage) const;
    QString databaseSetting(const QString &key, const QString &defaultValue = QString()) const;

private:
    bool ensureSchema(QString *errorMessage);
    bool syncScannedArchives(const QList<ScannedArchiveRecord> &scannedArchives,
                            bool fullRebuild,
                            const QString &libraryPath,
                            QString *errorMessage);

    QString m_connectionName;
    QSqlDatabase m_database;
    QString m_databasePath;
};
