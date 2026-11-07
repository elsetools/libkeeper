#include "appsettings.h"

#include <QStyle>

AppSettings::AppSettings()
    : m_settings(QStringLiteral("sttings.ini"), QSettings::IniFormat)
{
}

bool AppSettings::exportAsZip() const
{
    return m_settings.value(QStringLiteral("exportAsZip"), false).toBool();
}

void AppSettings::setExportAsZip(bool value)
{
    m_settings.setValue(QStringLiteral("exportAsZip"), value);
}

QVariant AppSettings::uiValue(const QString &key, const QVariant &defaultValue) const
{
    return m_settings.value(QStringLiteral("ui/") + key, defaultValue);
}

void AppSettings::setUiValue(const QString &key, const QVariant &value)
{
    m_settings.setValue(QStringLiteral("ui/") + key, value);
}

QString AppSettings::exportFolder() const
{
    return m_settings.value(QStringLiteral("exportFolder")).toString();
}

void AppSettings::setExportFolder(const QString &path)
{
    m_settings.setValue(QStringLiteral("exportFolder"), path);
}

QString AppSettings::exportPathTemplate() const
{
    return m_settings.value(QStringLiteral("exportPathTemplate"), QStringLiteral("%author/%title.fb2")).toString();
}

void AppSettings::setExportPathTemplate(const QString &templateString)
{
    m_settings.setValue(QStringLiteral("exportPathTemplate"), templateString);
}

QString AppSettings::collectionName() const
{
    return m_settings.value(QStringLiteral("collectionName"), QStringLiteral("Default")).toString();
}

void AppSettings::setCollectionName(const QString &name)
{
    m_settings.setValue(QStringLiteral("collectionName"), name);
}

QString AppSettings::sqlitePath() const
{
    return m_settings.value(QStringLiteral("sqlitePath")).toString();
}

void AppSettings::setSqlitePath(const QString &path)
{
    m_settings.setValue(QStringLiteral("sqlitePath"), path);
}

AppLanguage AppSettings::language() const
{
    return Strings::languageFromCode(m_settings.value(QStringLiteral("language"), QStringLiteral("en")).toString());
}

void AppSettings::setLanguage(AppLanguage language)
{
    m_settings.setValue(QStringLiteral("language"), Strings::languageCode(language));
}

AppTheme AppSettings::theme() const
{
    return Strings::themeFromCode(m_settings.value(QStringLiteral("theme"), QStringLiteral("light")).toString());
}

void AppSettings::setTheme(AppTheme theme)
{
    m_settings.setValue(QStringLiteral("theme"), Strings::themeCode(theme));
}

void AppSettings::applyTheme(QApplication &app) const
{
    const AppTheme currentTheme = theme();
    if (currentTheme == AppTheme::Dark) {
        QPalette palette;
        palette.setColor(QPalette::Window, QColor(32, 34, 39));
        palette.setColor(QPalette::WindowText, QColor(236, 239, 244));
        palette.setColor(QPalette::Base, QColor(26, 28, 33));
        palette.setColor(QPalette::AlternateBase, QColor(42, 45, 52));
        palette.setColor(QPalette::ToolTipBase, QColor(236, 239, 244));
        palette.setColor(QPalette::ToolTipText, QColor(236, 239, 244));
        palette.setColor(QPalette::Text, QColor(236, 239, 244));
        palette.setColor(QPalette::Button, QColor(49, 54, 63));
        palette.setColor(QPalette::ButtonText, QColor(236, 239, 244));
        palette.setColor(QPalette::BrightText, QColor(255, 99, 71));
        palette.setColor(QPalette::Highlight, QColor(88, 166, 255));
        palette.setColor(QPalette::HighlightedText, QColor(15, 17, 22));
        app.setPalette(palette);
        app.setStyleSheet(QStringLiteral(
            "QToolTip { color: #eceff4; background-color: #202227; border: 1px solid #58a6ff; }"
            "QTableView { gridline-color: #3b4252; }"
            "QHeaderView::section { background: #31363f; color: #eceff4; padding: 4px; }"
        ));
        return;
    }

    app.setPalette(app.style()->standardPalette());
    app.setStyleSheet(QString());
}
