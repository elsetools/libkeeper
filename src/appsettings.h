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

    QString collectionName() const;
    void setCollectionName(const QString &name);

    QString sqlitePath() const;
    void setSqlitePath(const QString &path);

    AppLanguage language() const;
    void setLanguage(AppLanguage language);

    AppTheme theme() const;
    void setTheme(AppTheme theme);

    bool exportAsZip() const;
    void setExportAsZip(bool value);

    // Window/table state (geometry, column widths, sort, filters) under the "ui/" group.
    QVariant uiValue(const QString &key, const QVariant &defaultValue = {}) const;
    void setUiValue(const QString &key, const QVariant &value);

    void applyTheme(QApplication &app) const;

private:
    QSettings m_settings;
};
