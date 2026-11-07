#pragma once

#include <QString>
#include <QList>
#include <QMetaType>

struct BookRecord {
    int id = -1;
    QString title;
    QString author;
    QString genre;
    QString series;
    int yearOfPublication = 0;
    int yearAddedToLibrary = 0;
    QString language;
    QString archivePath;
    QString entryPath;
};

struct ScannedArchiveRecord {
    QString pathToArchive;
    bool fullyScanned = false;
    int booksCount = 0;
};

Q_DECLARE_METATYPE(BookRecord)
Q_DECLARE_METATYPE(QList<BookRecord>)
