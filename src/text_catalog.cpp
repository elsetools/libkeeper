#include "text_catalog.h"

#include <QCoreApplication>
#include <QHash>

namespace {

const QHash<QString, QString> &englishText()
{
    static const QHash<QString, QString> values{
        {"app.title", "fb2lib"},
        {"button.create_db", "Create DB"},
        {"button.open_db", "Open DB"},
        {"button.export", "Export Books"},
        {"button.settings", "Settings"},
        {"dialog.create_db", "Create database"},
        {"dialog.scan_progress", "Creating database"},
        {"dialog.loading_db", "Loading database"},
        {"filter.title", "Title filter"},
        {"filter.author", "Author filter"},
        {"filter.genre", "Genre filter"},
        {"filter.language", "Language filter"},
        {"filter.year_pub_from", "Publication year from"},
        {"filter.year_pub_to", "Publication year to"},
        {"filter.year_added_from", "Added year from"},
        {"filter.year_added_to", "Added year to"},
        {"table.select", "Select"},
        {"table.title", "Title"},
        {"table.author", "Author"},
        {"table.genre", "Genre"},
        {"table.year_publication", "Year"},
        {"table.year_added", "Added"},
        {"table.language", "Language"},
        {"table.location", "Location"},
        {"table.collection", "Collection"},
        {"dialog.select_library", "Select library folder"},
        {"dialog.select_db", "Select SQLite database"},
        {"dialog.select_export", "Select export folder"},
        {"dialog.select_export_template", "Select export template"},
        {"dialog.settings", "Settings"},
        {"settings.collection_name", "Collection name"},
        {"settings.sqlite_path", "SQLite file path"},
        {"settings.db_name", "Database file name"},
        {"settings.database_folder", "Database folder"},
        {"settings.export_folder", "Export folder"},
        {"settings.export_template", "Export filename pattern"},
        {"settings.archive_folder", "Archive folder"},
        {"settings.theme", "Theme"},
        {"settings.theme_system", "System"},
        {"settings.theme_light", "Light"},
        {"settings.theme_dark", "Dark"},
        {"settings.language", "Language"},
        {"settings.browse", "Browse"},
        {"settings.ok", "OK"},
        {"settings.cancel", "Cancel"},
        {"settings.rebuild", "Full rebuild (unchecked: add only new and changed files)"},
        {"settings.rescan", "Rescan only not fully scanned"},
        {"settings.threads", "Threads"},
        {"settings.stop", "Stop"},
        {"message.invalid_create_db", "Invalid create DB settings. Please specify both database folder and archive folder."},
        {"message.scan_running", "Scanning archives..."},
        {"message.scan_progress", "Scanning %1 / %2: %3"},
        {"message.thread_progress", "Thread %1: %2 / %3 (%4)"},
        {"message.index_build", "Creating indexes..."},
        {"message.scan_canceled", "Scan canceled"},
        {"message.scan_skipped", "No archives to rescan"},
        {"message.db_created", "Database created: %1 books"},
        {"message.db_open_failed", "Failed to open database: %1"},
        {"message.no_changes", "Nothing to update"},
        {"message.no_export_folder", "Select an export folder in settings first."},
        {"message.export_done", "Exported %1 books"},
        {"message.nothing_selected", "No books selected."},
        {"message.scan_failed", "No supported books or archives were found."},
        {"message.scan_warning", "Scan finished with %1 warnings."},
        {"message.export_failed", "Failed to export: %1"},
        {"message.db_file", "Database: %1"},
        {"message.unzip_missing", "The 'unzip' command is required to read archived books."},
        {"message.open_db", "Database opened: %1"},
        {"message.loading_database", "Loading database: %1"},
        {"message.loading_database_progress", "Loading database: %1 / %2"},
        {"message.loading_database_done", "Database loaded"},
        {"settings.export_sample", "Available placeholders: %author %title %year %genre %series"},
        {"status.books_in_view", "Books in view: %1"},
        {"status.ready", "Ready"},
        {"button.update_db", "Update DB"},
        {"button.update_db_tooltip", "Scan the library folder for new or changed files and add them to the open database"},
        {"dialog.update_db", "Update database"},
        {"message.no_open_db", "Open or create a database first."},
        {"message.library_missing", "Library folder of this database is not available:\n%1\n\nMount it or use Create DB to choose the folder."},
        {"message.update_nothing", "Database is up to date: no new, changed or missing files."},
        {"message.update_summary", "Library folder: %1\n\nNew files: %2\nChanged files: %3\nFiles with read errors last time: %4\nFiles missing from disk: %5\nUnchanged files: %6"},
        {"update.retry_failed", "Rescan files that had read errors"},
        {"update.remove_missing", "Remove books whose files no longer exist"},
        {"update.many_missing", "More than half of the known files are missing. Is the library drive mounted? Removing them would delete most of the database."},
        {"message.saving_results", "Saving results..."},
        {"message.db_updated", "Database updated: %1 books from %2 files added or rescanned, %3 files removed"},
        {"message.migrating_database", "Preparing %1 for fast browsing: %2 / %3 rows"},
        {"status.selected", "Selected: %1"},
    };
    return values;
}

const QHash<QString, QString> &russianText()
{
    static const QHash<QString, QString> values{
        {"app.title", "fb2lib"},
        {"button.create_db", "Создать БД"},
        {"button.open_db", "Открыть БД"},
        {"button.export", "Экспортировать книги"},
        {"button.settings", "Настройки"},
        {"dialog.create_db", "Создание базы данных"},
        {"dialog.loading_db", "Загрузка базы данных"},
        {"filter.title", "Фильтр по названию"},
        {"filter.author", "Фильтр по автору"},
        {"filter.genre", "Фильтр по жанру"},
        {"filter.language", "Фильтр по языку"},
        {"filter.year_pub_from", "Год публикации от"},
        {"filter.year_pub_to", "Год публикации до"},
        {"filter.year_added_from", "Год добавления от"},
        {"filter.year_added_to", "Год добавления до"},
        {"table.select", "Выбор"},
        {"table.title", "Название"},
        {"table.author", "Автор"},
        {"table.genre", "Жанр"},
        {"table.year_publication", "Год"},
        {"table.year_added", "Добавлен"},
        {"table.language", "Язык"},
        {"table.location", "Файл"},
        {"table.collection", "Коллекция"},
        {"dialog.select_library", "Выберите папку библиотеки"},
        {"dialog.select_db", "Выберите файл SQLite"},
        {"dialog.select_export", "Выберите папку экспорта"},
        {"dialog.select_export_template", "Шаблон имени файла"},
        {"dialog.settings", "Настройки"},
        {"settings.collection_name", "Название коллекции"},
        {"settings.sqlite_path", "Путь SQLite"},
        {"settings.db_name", "Имя файла БД"},
        {"settings.database_folder", "Папка базы"},
        {"settings.export_folder", "Папка экспорта"},
        {"settings.export_template", "Шаблон имени выгрузки"},
        {"settings.archive_folder", "Папка архивов"},
        {"settings.theme", "Тема"},
        {"settings.theme_system", "Системная"},
        {"settings.theme_light", "Светлая"},
        {"settings.theme_dark", "Тёмная"},
        {"settings.language", "Язык"},
        {"settings.browse", "Обзор"},
        {"settings.ok", "ОК"},
        {"settings.cancel", "Отмена"},
        {"settings.rebuild", "Полная пересборка (без отметки: только новые и изменённые файлы)"},
        {"settings.rescan", "Пересканировать только не полностью"},
        {"settings.threads", "Потоки"},
        {"settings.stop", "Остановить"},
        {"message.invalid_create_db", "Неверные параметры создания БД. Укажите папки базы и архива."},
        {"message.scan_running", "Сканирование архивов..."},
        {"message.scan_progress", "Сканирование %1 / %2: %3"},
        {"message.thread_progress", "Поток %1: %2 / %3 (%4)"},
        {"message.index_build", "Создание индексов..."},
        {"message.scan_canceled", "Сканирование отменено"},
        {"message.scan_skipped", "Архивы для пересканирования отсутствуют"},
        {"message.db_created", "База создана: %1 книг"},
        {"message.db_open_failed", "Не удалось открыть базу данных: %1"},
        {"message.no_changes", "Нет изменений для обработки"},
        {"message.no_export_folder", "Сначала выберите папку экспорта в настройках."},
        {"message.export_done", "Экспортировано книг: %1"},
        {"message.nothing_selected", "Книги не выбраны."},
        {"message.scan_failed", "Поддерживаемые книги или архивы не найдены."},
        {"message.scan_warning", "Сканирование завершено, предупреждений: %1."},
        {"message.export_failed", "Не удалось экспортировать: %1"},
        {"message.db_file", "База данных: %1"},
        {"message.unzip_missing", "Для чтения архивов нужна команда 'unzip'."},
        {"message.open_db", "База открыта: %1"},
        {"message.loading_database", "Загрузка базы данных: %1"},
        {"message.loading_database_progress", "Загрузка базы данных: %1 / %2"},
        {"message.loading_database_done", "База данных загружена"},
        {"settings.export_sample", "Доступные подстановки: %author %title %year %genre %series"},
        {"status.books_in_view", "Книг в списке: %1"},
        {"status.ready", "Готово"},
        {"button.update_db", "Обновить БД"},
        {"button.update_db_tooltip", "Найти в папке библиотеки новые или изменённые файлы и добавить их в открытую базу"},
        {"dialog.update_db", "Обновление базы данных"},
        {"message.no_open_db", "Сначала откройте или создайте базу данных."},
        {"message.library_missing", "Папка библиотеки этой базы недоступна:\n%1\n\nПодключите её или выберите папку через «Создать БД»."},
        {"message.update_nothing", "База актуальна: новых, изменённых или удалённых файлов нет."},
        {"message.update_summary", "Папка библиотеки: %1\n\nНовых файлов: %2\nИзменённых файлов: %3\nФайлов с ошибками чтения: %4\nОтсутствующих на диске: %5\nБез изменений: %6"},
        {"update.retry_failed", "Повторно сканировать файлы с ошибками чтения"},
        {"update.remove_missing", "Удалить книги, файлов которых больше нет"},
        {"update.many_missing", "Отсутствует больше половины известных файлов. Подключён ли диск с библиотекой? Удаление сотрёт большую часть базы."},
        {"message.saving_results", "Сохранение результатов..."},
        {"message.db_updated", "База обновлена: %1 книг из %2 файлов добавлено или пересканировано, удалено файлов: %3"},
        {"message.migrating_database", "Подготовка %1 к быстрому просмотру: %2 / %3 строк"},
        {"status.selected", "Отмечено: %1"},
    };
    return values;
}

const QHash<QString, QString> &belarusianText()
{
    static const QHash<QString, QString> values{
        {"app.title", "fb2lib"},
        {"button.create_db", "Стварыць БД"},
        {"button.open_db", "Адкрыць БД"},
        {"button.export", "Экспартаваць кнігі"},
        {"button.settings", "Налады"},
        {"dialog.create_db", "Стварэнне базы дадзеных"},
        {"dialog.loading_db", "Загрузка базы дадзеных"},
        {"filter.title", "Фільтр па назве"},
        {"filter.author", "Фільтр па аўтары"},
        {"filter.genre", "Фільтр па жанры"},
        {"filter.language", "Фільтр па мове"},
        {"filter.year_pub_from", "Год публікацыі ад"},
        {"filter.year_pub_to", "Год публікацыі да"},
        {"filter.year_added_from", "Год дадавання ад"},
        {"filter.year_added_to", "Год дадавання да"},
        {"table.select", "Выбар"},
        {"table.title", "Назва"},
        {"table.author", "Аўтар"},
        {"table.genre", "Жанр"},
        {"table.year_publication", "Год"},
        {"table.year_added", "Дададзена"},
        {"table.language", "Мова"},
        {"table.location", "Файл"},
        {"table.collection", "Калекцыя"},
        {"dialog.select_library", "Абярыце папку бібліятэкі"},
        {"dialog.select_db", "Абраць SQLite файл"},
        {"dialog.select_export", "Абярыце папку экспарту"},
        {"dialog.select_export_template", "Шаблон імя файла"},
        {"dialog.settings", "Налады"},
        {"settings.collection_name", "Назва калекцыі"},
        {"settings.sqlite_path", "Шлях да SQLite"},
        {"settings.db_name", "Імя файла БД"},
        {"settings.database_folder", "Папка базы"},
        {"settings.export_folder", "Папка экспарту"},
        {"settings.export_template", "Шаблон імя файла для экспарту"},
        {"settings.archive_folder", "Папка архіваў"},
        {"settings.theme", "Тэма"},
        {"settings.theme_system", "Сістэмная"},
        {"settings.theme_light", "Светлая"},
        {"settings.theme_dark", "Цёмная"},
        {"settings.language", "Мова"},
        {"settings.browse", "Агляд"},
        {"settings.ok", "ОК"},
        {"settings.cancel", "Скасаваць"},
        {"settings.rebuild", "Поўная перабудова (без адзнакі: толькі новыя і змененыя файлы)"},
        {"settings.rescan", "Перапраглядзець толькі няпоўна прасканаваныя"},
        {"settings.threads", "Патокі"},
        {"settings.stop", "Спыніць"},
        {"message.invalid_create_db", "Няправільныя параметры стварэння БД. Укажыце каталог базы і архіваў."},
        {"message.scan_running", "Ідзе сканаванне архіваў..."},
        {"message.scan_progress", "Сканаванне %1 / %2: %3"},
        {"message.thread_progress", "Паток %1: %2 / %3 (%4)"},
        {"message.index_build", "Стварэнне індэксаў..."},
        {"message.scan_canceled", "Сканаванне скасавана"},
        {"message.scan_skipped", "Няма архіваў для паўторнага сканавання"},
        {"message.db_created", "База створана: %1 кніг"},
        {"message.db_open_failed", "Не ўдалося адкрыць базу дадзеных: %1"},
        {"message.no_changes", "Няма змен для апрацоўкі"},
        {"message.no_export_folder", "Спачатку абярыце папку экспарту ў наладах."},
        {"message.export_done", "Экспартавана кніг: %1"},
        {"message.nothing_selected", "Кнігі не выбраны."},
        {"message.scan_failed", "Падтрыманыя кнігі або архівы не знойдзены."},
        {"message.scan_warning", "Сканаванне скончана, папярэджанняў: %1."},
        {"message.export_failed", "Не ўдалося экспартаваць: %1"},
        {"message.db_file", "База дадзеных: %1"},
        {"message.unzip_missing", "Для чытання архіваў патрэбна каманда 'unzip'."},
        {"message.open_db", "База адкрыта: %1"},
        {"message.loading_database", "Загрузка базы дадзеных: %1"},
        {"message.loading_database_progress", "Загрузка базы дадзеных: %1 / %2"},
        {"message.loading_database_done", "База дадзеных загружана"},
        {"settings.export_sample", "Дасяжныя запаўненні: %author %title %year %genre %series"},
        {"status.books_in_view", "Кніг у спісе: %1"},
        {"status.ready", "Гатова"},
        {"button.update_db", "Абнавіць БД"},
        {"button.update_db_tooltip", "Знайсці ў тэчцы бібліятэкі новыя ці змененыя файлы і дадаць іх у адкрытую базу"},
        {"dialog.update_db", "Абнаўленне базы даных"},
        {"message.no_open_db", "Спачатку адкрыйце або стварыце базу даных."},
        {"message.library_missing", "Тэчка бібліятэкі гэтай базы недаступная:\n%1\n\nПадключыце яе або абярыце тэчку праз «Стварыць БД»."},
        {"message.update_nothing", "База актуальная: новых, змененых або выдаленых файлаў няма."},
        {"message.update_summary", "Тэчка бібліятэкі: %1\n\nНовых файлаў: %2\nЗмененых файлаў: %3\nФайлаў з памылкамі чытання: %4\nАдсутных на дыску: %5\nБез змен: %6"},
        {"update.retry_failed", "Паўторна сканаваць файлы з памылкамі чытання"},
        {"update.remove_missing", "Выдаліць кнігі, файлаў якіх больш няма"},
        {"update.many_missing", "Адсутнічае больш за палову вядомых файлаў. Ці падключаны дыск з бібліятэкай? Выдаленне сатрэ большую частку базы."},
        {"message.saving_results", "Захаванне вынікаў..."},
        {"message.db_updated", "База абноўлена: %1 кніг з %2 файлаў дададзена або перасканавана, выдалена файлаў: %3"},
        {"message.migrating_database", "Падрыхтоўка %1 да хуткага прагляду: %2 / %3 радкоў"},
        {"status.selected", "Адзначана: %1"},
    };
    return values;
}

const QHash<QString, QString> &dictionary(AppLanguage language)
{
    switch (language) {
    case AppLanguage::Russian:
        return russianText();
    case AppLanguage::Belarusian:
        return belarusianText();
    case AppLanguage::English:
    default:
        return englishText();
    }
}

} // namespace

QString Strings::text(const QString &key, AppLanguage language)
{
    const QString translated = QCoreApplication::translate("Strings", key.toUtf8().constData());
    if (!translated.isEmpty() && translated != key) {
        return translated;
    }
    const auto &localized = dictionary(language);
    return localized.value(key, key);
}

QString Strings::languageLabel(AppLanguage language)
{
    switch (language) {
    case AppLanguage::Russian:
        return QStringLiteral("Русский");
    case AppLanguage::Belarusian:
        return QStringLiteral("Беларуская");
    case AppLanguage::English:
    default:
        return QStringLiteral("English");
    }
}

QString Strings::themeLabel(AppTheme theme, AppLanguage language)
{
    if (theme == AppTheme::System) {
        switch (language) {
        case AppLanguage::Russian:
            return QStringLiteral("Системная");
        case AppLanguage::Belarusian:
            return QStringLiteral("Сістэмная");
        case AppLanguage::English:
        default:
            return QStringLiteral("System");
        }
    }

    if (theme == AppTheme::Dark) {
        switch (language) {
        case AppLanguage::Russian:
            return QStringLiteral("Тёмная");
        case AppLanguage::Belarusian:
            return QStringLiteral("Цёмная");
        case AppLanguage::English:
        default:
            return QStringLiteral("Dark");
        }
    }

    switch (language) {
    case AppLanguage::Russian:
        return QStringLiteral("Светлая");
    case AppLanguage::Belarusian:
        return QStringLiteral("Светлая");
    case AppLanguage::English:
    default:
        return QStringLiteral("Light");
    }
}

AppLanguage Strings::languageFromCode(const QString &code)
{
    if (code == QStringLiteral("ru")) {
        return AppLanguage::Russian;
    }
    if (code == QStringLiteral("be")) {
        return AppLanguage::Belarusian;
    }
    return AppLanguage::English;
}

QString Strings::languageCode(AppLanguage language)
{
    switch (language) {
    case AppLanguage::Russian:
        return QStringLiteral("ru");
    case AppLanguage::Belarusian:
        return QStringLiteral("be");
    case AppLanguage::English:
    default:
        return QStringLiteral("en");
    }
}

AppTheme Strings::themeFromCode(const QString &code)
{
    if (code == QStringLiteral("dark")) {
        return AppTheme::Dark;
    }
    if (code == QStringLiteral("system")) {
        return AppTheme::System;
    }
    return AppTheme::Light;
}

QString Strings::themeCode(AppTheme theme)
{
    switch (theme) {
    case AppTheme::System:
        return QStringLiteral("system");
    case AppTheme::Dark:
        return QStringLiteral("dark");
    case AppTheme::Light:
    default:
        return QStringLiteral("light");
    }
}
