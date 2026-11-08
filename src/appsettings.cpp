#include "appsettings.h"

#include <QStyle>

AppSettings::AppSettings()
    : m_settings(QStringLiteral("sttings.ini"), QSettings::IniFormat)
{
}

bool AppSettings::exportAsZip() const
{
    return exportFormat() == QStringLiteral("fb2.zip");
}

void AppSettings::setExportAsZip(bool value)
{
    setExportFormat(value ? QStringLiteral("fb2.zip") : QStringLiteral("fb2"));
}

// ---- profiles ----------------------------------------------------------------------------
// Stored as profiles/ids = [p1, p2, …], profile/<id>/name, profile/<id>/<key>.
// The first run converts the old flat keys into the profile "Default".

void AppSettings::ensureProfiles()
{
    if (!m_settings.value(QStringLiteral("profiles/ids")).toStringList().isEmpty()) {
        return;
    }
    const QString id = QStringLiteral("p1");
    m_settings.setValue(QStringLiteral("profiles/ids"), QStringList{id});
    m_settings.setValue(QStringLiteral("profiles/current"), id);
    m_settings.setValue(QStringLiteral("profile/p1/name"),
                        m_settings.value(QStringLiteral("collectionName"), QStringLiteral("Default")).toString());
    for (const char *key : {"exportFolder", "exportPathTemplate", "collectionName", "sqlitePath"}) {
        const QVariant value = m_settings.value(QLatin1String(key));
        if (value.isValid()) {
            m_settings.setValue(QStringLiteral("profile/p1/") + QLatin1String(key), value);
        }
    }
    if (m_settings.value(QStringLiteral("exportAsZip"), false).toBool()) {
        m_settings.setValue(QStringLiteral("profile/p1/exportFormat"), QStringLiteral("fb2.zip"));
    }
}

QString AppSettings::profileKey(const QString &key) const
{
    const_cast<AppSettings *>(this)->ensureProfiles();
    return QStringLiteral("profile/%1/%2").arg(currentProfile(), key);
}

QStringList AppSettings::profileIds() const
{
    const_cast<AppSettings *>(this)->ensureProfiles();
    return m_settings.value(QStringLiteral("profiles/ids")).toStringList();
}

QString AppSettings::profileName(const QString &id) const
{
    return m_settings.value(QStringLiteral("profile/%1/name").arg(id), id).toString();
}

QString AppSettings::currentProfile() const
{
    const QStringList ids = m_settings.value(QStringLiteral("profiles/ids")).toStringList();
    const QString current = m_settings.value(QStringLiteral("profiles/current")).toString();
    return ids.contains(current) ? current : ids.value(0, QStringLiteral("p1"));
}

void AppSettings::setCurrentProfile(const QString &id)
{
    if (profileIds().contains(id)) {
        m_settings.setValue(QStringLiteral("profiles/current"), id);
    }
}

QString AppSettings::addProfile(const QString &name)
{
    QStringList ids = profileIds();
    int number = 1;
    while (ids.contains(QStringLiteral("p%1").arg(number))) {
        ++number;
    }
    const QString id = QStringLiteral("p%1").arg(number);
    ids << id;
    m_settings.setValue(QStringLiteral("profiles/ids"), ids);
    m_settings.setValue(QStringLiteral("profile/%1/name").arg(id), name);
    return id;
}

void AppSettings::renameProfile(const QString &id, const QString &name)
{
    m_settings.setValue(QStringLiteral("profile/%1/name").arg(id), name);
}

void AppSettings::removeProfile(const QString &id)
{
    QStringList ids = profileIds();
    if (ids.size() <= 1 || !ids.removeOne(id)) {
        return;
    }
    m_settings.setValue(QStringLiteral("profiles/ids"), ids);
    m_settings.remove(QStringLiteral("profile/") + id);
    if (m_settings.value(QStringLiteral("profiles/current")).toString() == id) {
        m_settings.setValue(QStringLiteral("profiles/current"), ids.first());
    }
}

QString AppSettings::exportFormat() const
{
    const QString format = m_settings.value(profileKey(QStringLiteral("exportFormat")), QStringLiteral("fb2")).toString();
    return QStringList{QStringLiteral("fb2"), QStringLiteral("fb2.zip"), QStringLiteral("epub"), QStringLiteral("azw3"),
                QStringLiteral("mobi")}.contains(format)
        ? format
        : QStringLiteral("fb2");
}

void AppSettings::setExportFormat(const QString &format)
{
    m_settings.setValue(profileKey(QStringLiteral("exportFormat")), format);
}

bool AppSettings::writeMetadataOnExport() const
{
    return m_settings.value(profileKey(QStringLiteral("writeMetadata")), false).toBool();
}

void AppSettings::setWriteMetadataOnExport(bool value)
{
    m_settings.setValue(profileKey(QStringLiteral("writeMetadata")), value);
}

QVariantMap AppSettings::filterPresets() const
{
    return m_settings.value(profileKey(QStringLiteral("filterPresets"))).toMap();
}

void AppSettings::setFilterPresets(const QVariantMap &presets)
{
    m_settings.setValue(profileKey(QStringLiteral("filterPresets")), presets);
}

QString AppSettings::readerCommand(const QString &format) const
{
    return m_settings.value(QStringLiteral("readers/") + format).toString();
}

void AppSettings::setReaderCommand(const QString &format, const QString &command)
{
    m_settings.setValue(QStringLiteral("readers/") + format, command.trimmed());
}

QString AppSettings::converterCommand() const
{
    const QString command = m_settings.value(QStringLiteral("converterCommand"), QStringLiteral("builtin")).toString();
    // Before the native converter the default "ebook-convert %in %out" was stored on every
    // settings save; treat that untouched old default as "builtin".
    return command == QStringLiteral("ebook-convert %in %out") ? QStringLiteral("builtin") : command;
}

void AppSettings::setConverterCommand(const QString &command)
{
    m_settings.setValue(QStringLiteral("converterCommand"), command.trimmed());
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
    return m_settings.value(profileKey(QStringLiteral("exportFolder"))).toString();
}

void AppSettings::setExportFolder(const QString &path)
{
    m_settings.setValue(profileKey(QStringLiteral("exportFolder")), path);
}

QString AppSettings::exportPathTemplate() const
{
    return m_settings.value(profileKey(QStringLiteral("exportPathTemplate")), QStringLiteral("%author/%title.fb2")).toString();
}

void AppSettings::setExportPathTemplate(const QString &templateString)
{
    m_settings.setValue(profileKey(QStringLiteral("exportPathTemplate")), templateString);
}

QString AppSettings::collectionName() const
{
    return m_settings.value(profileKey(QStringLiteral("collectionName")), QStringLiteral("Default")).toString();
}

void AppSettings::setCollectionName(const QString &name)
{
    m_settings.setValue(profileKey(QStringLiteral("collectionName")), name);
}

QString AppSettings::sqlitePath() const
{
    return m_settings.value(profileKey(QStringLiteral("sqlitePath"))).toString();
}

void AppSettings::setSqlitePath(const QString &path)
{
    m_settings.setValue(profileKey(QStringLiteral("sqlitePath")), path);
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
