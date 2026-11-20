#pragma once

#include "text_catalog.h"

#include <QApplication>
#include <QPalette>
#include <QSettings>
#include <QString>

class AppSettings {
public:
    AppSettings();

    QString exportFolder() const;
    void setExportFolder(const QString &path);

    QString exportPathTemplate() const;
    void setExportPathTemplate(const QString &templateString);

    QString collectionName() const;              // name of the current collection
    void setCollectionName(const QString &name);

    QString sqlitePath() const;
    void setSqlitePath(const QString &path);

    AppLanguage language() const;
    void setLanguage(AppLanguage language);

    AppTheme theme() const;
    void setTheme(AppTheme theme);

    bool exportAsZip() const;          // exportFormat() == "fb2.zip"
    void setExportAsZip(bool value);

    // ---- collections: each has its own DB, export folder/template/format, presets ----
    // (called "profiles" before; old settings are converted on first use)
    QStringList collectionIds() const;
    QString collectionName(const QString &id) const;
    QString currentCollection() const;     // id of the active collection (Update, Tools act on it)
    void setCurrentCollection(const QString &id);
    QString addCollection(const QString &name);  // returns the new id
    void renameCollection(const QString &id, const QString &name);
    void removeCollection(const QString &id);    // never the last one
    // Collections whose books are shown together (always includes the current one, first).
    QStringList visibleCollections() const;
    void setVisibleCollections(const QStringList &ids);
    // Any collection's own keys ("sqlitePath", "libraryPath", …).
    QVariant collectionValue(const QString &id, const QString &key, const QVariant &defaultValue = {}) const;
    void setCollectionValue(const QString &id, const QString &key, const QVariant &value);

    // "fb2" | "fb2.zip" | "epub" | "azw3" | "mobi" (epub/azw3/mobi = converted with converterCommand();
    // azw3 = Kindle KF8, mobi = older Kindles)
    QString exportFormat() const;
    void setExportFormat(const QString &format);
    bool writeMetadataOnExport() const;  // write corrected metadata into exported .fb2
    void setWriteMetadataOnExport(bool value);
    QVariantMap filterPresets() const;   // name → BookFilter::toVariantMap()
    void setFilterPresets(const QVariantMap &presets);

    // ---- global ----
    // Command to open a book of `format` ("fb2", "epub", "pdf", "djvu", …); "" = system default application.
    // %f is replaced by the file path (appended when missing).
    QString readerCommand(const QString &format) const;
    void setReaderCommand(const QString &format, const QString &command);
    // "builtin" (default) = native C++ converter for epub/azw3/mobi; anything else is an
    // external command where %in / %out are replaced by the file paths (e.g. Calibre's
    // "ebook-convert %in %out").
    QString converterCommand() const;
    void setConverterCommand(const QString &command);

    // Window/table state (geometry, column widths, sort, filters) under the "ui/" group.
    QVariant uiValue(const QString &key, const QVariant &defaultValue = {}) const;
    void setUiValue(const QString &key, const QVariant &value);

    void applyTheme(QApplication &app) const;

private:
    QString collectionKey(const QString &key) const;
    void ensureCollections();
    QSettings m_settings;
};
