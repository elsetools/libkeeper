#include "appsettings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStyle>

namespace {

// "settings.ini" in the working directory (portable / development setups) when it exists,
// LIBKEEPER_SETTINGS when set; otherwise the per-user config folder, so an AppImage, a macOS
// bundle started from Finder or an installed Windows app keep their settings.
// Before the rename to LibKeeper the app was "fb2lib": its settings are copied over once.
void copyOldSettings(const QString &newPath)
{
    if (QFileInfo::exists(newPath)) {
        return;
    }
    const QString config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QStringList oldPaths{
        QDir(config).filePath(QStringLiteral("fb2lib/fb2lib/settings.ini")),  // Linux, macOS
        QDir(config).filePath(QStringLiteral("fb2lib/sttings.ini")),          // Windows installer's working folder
        QDir(config).filePath(QStringLiteral("fb2lib/settings.ini")),         // command line
    };
    for (const QString &oldPath : oldPaths) {
        if (QFileInfo::exists(oldPath)) {
            QFile::copy(oldPath, newPath);
            return;
        }
    }
}

QString settingsFilePath()
{
    QString explicitPath = qEnvironmentVariable("LIBKEEPER_SETTINGS");
    if (explicitPath.isEmpty()) {
        explicitPath = qEnvironmentVariable("FB2LIB_SETTINGS");
    }
    if (!explicitPath.isEmpty()) {
        return explicitPath;
    }
    // Portable settings file in the working directory. Older versions spelled it "sttings.ini"
    // (a typo); such a file is renamed once.
    const QString portable = QStringLiteral("settings.ini");
    const QString misspelled = QStringLiteral("sttings.ini");
    if (!QFileInfo::exists(portable) && QFileInfo::exists(misspelled)) {
        if (!QFile::rename(misspelled, portable)) {
            return misspelled;
        }
    }
    if (QFileInfo::exists(portable)) {
        return portable;
    }
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (folder.isEmpty()) {
        return portable;
    }
    QDir().mkpath(folder);
    const QString path = QDir(folder).filePath(QStringLiteral("settings.ini"));
    copyOldSettings(path);
    return path;
}

} // namespace

AppSettings::AppSettings()
    : m_settings(settingsFilePath(), QSettings::IniFormat)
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

// ---- collections ---------------------------------------------------------------------------
// Stored as collections/ids = [p1, p2, …], collections/current, collections/visible and
// collection/<id>/name, collection/<id>/<key>. Older versions called them "profiles"
// (profiles/ids, profile/<id>/…); before that the keys were flat. Both are converted once.

void AppSettings::ensureCollections()
{
    if (!m_settings.value(QStringLiteral("collections/ids")).toStringList().isEmpty()) {
        return;
    }
    const QStringList profiles = m_settings.value(QStringLiteral("profiles/ids")).toStringList();
    if (!profiles.isEmpty()) {
        for (const QString &id : profiles) {
            m_settings.beginGroup(QStringLiteral("profile/") + id);
            const QStringList keys = m_settings.allKeys();
            QHash<QString, QVariant> values;
            for (const QString &key : keys) {
                values.insert(key, m_settings.value(key));
            }
            m_settings.endGroup();
            for (auto it = values.cbegin(); it != values.cend(); ++it) {
                m_settings.setValue(QStringLiteral("collection/%1/%2").arg(id, it.key()), it.value());
            }
        }
        m_settings.setValue(QStringLiteral("collections/ids"), profiles);
        m_settings.setValue(QStringLiteral("collections/current"), m_settings.value(QStringLiteral("profiles/current")));
        // The old keys stay: an older libkeeper started on the same settings still finds its profiles.
        return;
    }
    const QString id = QStringLiteral("p1");
    m_settings.setValue(QStringLiteral("collections/ids"), QStringList{id});
    m_settings.setValue(QStringLiteral("collections/current"), id);
    m_settings.setValue(QStringLiteral("collection/p1/name"),
                        m_settings.value(QStringLiteral("collectionName"), QStringLiteral("Default")).toString());
    for (const char *key : {"exportFolder", "exportPathTemplate", "sqlitePath"}) {
        const QVariant value = m_settings.value(QLatin1String(key));
        if (value.isValid()) {
            m_settings.setValue(QStringLiteral("collection/p1/") + QLatin1String(key), value);
        }
    }
    if (m_settings.value(QStringLiteral("exportAsZip"), false).toBool()) {
        m_settings.setValue(QStringLiteral("collection/p1/exportFormat"), QStringLiteral("fb2.zip"));
    }
}

QString AppSettings::collectionKey(const QString &key) const
{
    const_cast<AppSettings *>(this)->ensureCollections();
    return QStringLiteral("collection/%1/%2").arg(currentCollection(), key);
}

QStringList AppSettings::collectionIds() const
{
    const_cast<AppSettings *>(this)->ensureCollections();
    return m_settings.value(QStringLiteral("collections/ids")).toStringList();
}

QString AppSettings::collectionName(const QString &id) const
{
    const_cast<AppSettings *>(this)->ensureCollections();
    return m_settings.value(QStringLiteral("collection/%1/name").arg(id), id).toString();
}

QString AppSettings::currentCollection() const
{
    const_cast<AppSettings *>(this)->ensureCollections();
    const QStringList ids = m_settings.value(QStringLiteral("collections/ids")).toStringList();
    const QString current = m_settings.value(QStringLiteral("collections/current")).toString();
    return ids.contains(current) ? current : ids.value(0, QStringLiteral("p1"));
}

void AppSettings::setCurrentCollection(const QString &id)
{
    if (collectionIds().contains(id)) {
        m_settings.setValue(QStringLiteral("collections/current"), id);
    }
}

QString AppSettings::addCollection(const QString &name)
{
    QStringList ids = collectionIds();
    int number = 1;
    while (ids.contains(QStringLiteral("p%1").arg(number))) {
        ++number;
    }
    const QString id = QStringLiteral("p%1").arg(number);
    ids << id;
    m_settings.setValue(QStringLiteral("collections/ids"), ids);
    m_settings.setValue(QStringLiteral("collection/%1/name").arg(id), name);
    return id;
}

void AppSettings::renameCollection(const QString &id, const QString &name)
{
    m_settings.setValue(QStringLiteral("collection/%1/name").arg(id), name);
}

void AppSettings::removeCollection(const QString &id)
{
    QStringList ids = collectionIds();
    if (ids.size() <= 1 || !ids.removeOne(id)) {
        return;
    }
    m_settings.setValue(QStringLiteral("collections/ids"), ids);
    m_settings.remove(QStringLiteral("collection/") + id);
    QStringList visible = visibleCollections();
    visible.removeAll(id);
    m_settings.setValue(QStringLiteral("collections/visible"), visible);
    if (m_settings.value(QStringLiteral("collections/current")).toString() == id) {
        m_settings.setValue(QStringLiteral("collections/current"), ids.first());
    }
}

QStringList AppSettings::visibleCollections() const
{
    const QStringList ids = collectionIds();
    QStringList visible;
    for (const QString &id : m_settings.value(QStringLiteral("collections/visible")).toStringList()) {
        if (ids.contains(id) && !visible.contains(id)) {
            visible << id;
        }
    }
    const QString current = currentCollection();
    if (!visible.contains(current)) {
        visible.prepend(current);
    }
    return visible;
}

void AppSettings::setVisibleCollections(const QStringList &ids)
{
    m_settings.setValue(QStringLiteral("collections/visible"), ids);
}

QVariant AppSettings::collectionValue(const QString &id, const QString &key, const QVariant &defaultValue) const
{
    return m_settings.value(QStringLiteral("collection/%1/%2").arg(id, key), defaultValue);
}

void AppSettings::setCollectionValue(const QString &id, const QString &key, const QVariant &value)
{
    m_settings.setValue(QStringLiteral("collection/%1/%2").arg(id, key), value);
}

QString AppSettings::exportFormat() const
{
    const QString format = m_settings.value(collectionKey(QStringLiteral("exportFormat")), QStringLiteral("fb2")).toString();
    return QStringList{QStringLiteral("fb2"), QStringLiteral("fb2.zip"), QStringLiteral("epub"), QStringLiteral("azw3"),
                QStringLiteral("mobi")}.contains(format)
        ? format
        : QStringLiteral("fb2");
}

void AppSettings::setExportFormat(const QString &format)
{
    m_settings.setValue(collectionKey(QStringLiteral("exportFormat")), format);
}

bool AppSettings::writeMetadataOnExport() const
{
    return m_settings.value(collectionKey(QStringLiteral("writeMetadata")), false).toBool();
}

void AppSettings::setWriteMetadataOnExport(bool value)
{
    m_settings.setValue(collectionKey(QStringLiteral("writeMetadata")), value);
}

QVariantMap AppSettings::filterPresets() const
{
    return m_settings.value(collectionKey(QStringLiteral("filterPresets"))).toMap();
}

void AppSettings::setFilterPresets(const QVariantMap &presets)
{
    m_settings.setValue(collectionKey(QStringLiteral("filterPresets")), presets);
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
    return m_settings.value(collectionKey(QStringLiteral("exportFolder"))).toString();
}

void AppSettings::setExportFolder(const QString &path)
{
    m_settings.setValue(collectionKey(QStringLiteral("exportFolder")), path);
}

QString AppSettings::exportPathTemplate() const
{
    return m_settings.value(collectionKey(QStringLiteral("exportPathTemplate")), QStringLiteral("%author/%title.fb2")).toString();
}

void AppSettings::setExportPathTemplate(const QString &templateString)
{
    m_settings.setValue(collectionKey(QStringLiteral("exportPathTemplate")), templateString);
}

QString AppSettings::collectionName() const
{
    return collectionName(currentCollection());
}

void AppSettings::setCollectionName(const QString &name)
{
    renameCollection(currentCollection(), name);
}

QString AppSettings::sqlitePath() const
{
    return m_settings.value(collectionKey(QStringLiteral("sqlitePath"))).toString();
}

void AppSettings::setSqlitePath(const QString &path)
{
    m_settings.setValue(collectionKey(QStringLiteral("sqlitePath")), path);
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
