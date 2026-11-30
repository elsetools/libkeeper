//! UI strings in en/ru/be. Keys and wording shared with the desktop app are copied from
//! src/text_catalog.cpp; `web.*` keys are specific to the web interface.

use std::collections::HashMap;
use std::sync::OnceLock;

use axum::http::HeaderMap;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Lang {
    #[default]
    En,
    Ru,
    Be,
}

impl Lang {
    pub const ALL: [Lang; 3] = [Lang::En, Lang::Ru, Lang::Be];

    pub fn code(self) -> &'static str {
        match self {
            Lang::En => "en",
            Lang::Ru => "ru",
            Lang::Be => "be",
        }
    }

    /// Native name, as in Strings::languageLabel().
    pub fn label(self) -> &'static str {
        match self {
            Lang::En => "English",
            Lang::Ru => "Русский",
            Lang::Be => "Беларуская",
        }
    }

    pub fn from_code(code: &str) -> Option<Lang> {
        match code.trim().to_ascii_lowercase().as_str() {
            "en" => Some(Lang::En),
            "ru" => Some(Lang::Ru),
            "be" => Some(Lang::Be),
            _ => None,
        }
    }

    /// Cookie `ui_lang`, then Accept-Language, then English.
    pub fn from_headers(headers: &HeaderMap) -> Lang {
        if let Some(l) = crate::auth::cookie(headers, "ui_lang").and_then(|c| Lang::from_code(&c)) {
            return l;
        }
        if let Some(al) = headers.get("accept-language").and_then(|v| v.to_str().ok()) {
            for part in al.split(',') {
                let tag = part.split(';').next().unwrap_or("").trim();
                let primary = tag.split('-').next().unwrap_or("");
                if let Some(l) = Lang::from_code(primary) {
                    return l;
                }
            }
        }
        Lang::En
    }

    pub fn t(self, key: &str) -> &'static str {
        let idx = match self {
            Lang::En => 0,
            Lang::Ru => 1,
            Lang::Be => 2,
        };
        match table().get(key) {
            Some(v) => v[idx],
            None => "??",
        }
    }

    /// Translate and replace `%1`, `%2`, ... (desktop placeholder style).
    pub fn tf(self, key: &str, args: &[&str]) -> String {
        let mut s = self.t(key).to_owned();
        for (i, a) in args.iter().enumerate().rev() {
            s = s.replace(&format!("%{}", i + 1), a);
        }
        s
    }
}

type Row = (&'static str, [&'static str; 3]);

const STRINGS: &[Row] = &[
    // --- copied from src/text_catalog.cpp ---
    ("app.title", ["LibKeeper", "LibKeeper", "LibKeeper"]),
    ("filter.title", ["Title filter", "Фильтр по названию", "Фільтр па назве"]),
    ("filter.author", ["Author filter", "Фильтр по автору", "Фільтр па аўтары"]),
    ("filter.genre", ["Genre (type or pick)", "Жанр (введите или выберите)", "Жанр (увядзіце або абярыце)"]),
    ("filter.series", ["Series filter", "Фильтр по серии", "Фільтр па серыі"]),
    ("filter.genre_all", ["All genres", "Все жанры", "Усе жанры"]),
    ("filter.hide_duplicates", ["Hide duplicates", "Скрыть дубликаты", "Схаваць дублікаты"]),
    ("filter.hide_duplicates_tooltip", [
        "Show one copy of books with the same title and author (the largest file)",
        "Показывать одну копию книг с одинаковыми названием и автором (самый большой файл)",
        "Паказваць адну копію кніг з аднолькавымі назвай і аўтарам (найбольшы файл)",
    ]),
    ("status.searching", ["Searching…", "Поиск…", "Пошук…"]),
    ("filter.language", ["Language filter", "Фильтр по языку", "Фільтр па мове"]),
    ("filter.year_pub_from", ["Publication year from", "Год публикации от", "Год публікацыі ад"]),
    ("filter.year_pub_to", ["Publication year to", "Год публикации до", "Год публікацыі да"]),
    ("filter.year_added_from", ["Added year from", "Год добавления от", "Год дадавання ад"]),
    ("filter.year_added_to", ["Added year to", "Год добавления до", "Год дадавання да"]),
    ("table.select", ["Select", "Выбор", "Выбар"]),
    ("table.title", ["Title", "Название", "Назва"]),
    ("table.author", ["Author", "Автор", "Аўтар"]),
    ("table.genre", ["Genre", "Жанр", "Жанр"]),
    ("table.year_publication", ["Year", "Год", "Год"]),
    ("table.year_added", ["Added", "Добавлен", "Дададзена"]),
    ("table.language", ["Language", "Язык", "Мова"]),
    ("table.location", ["Location", "Файл", "Файл"]),
    ("table.collection", ["Collection", "Коллекция", "Калекцыя"]),
    ("settings.language", ["Language", "Язык", "Мова"]),
    ("message.nothing_selected", ["No books selected.", "Книги не выбраны.", "Кнігі не выбраны."]),
    ("message.scan_running", ["Scanning archives...", "Сканирование архивов...", "Ідзе сканаванне архіваў..."]),
    ("message.scan_warning", [
        "Scan finished with %1 warnings.",
        "Сканирование завершено, предупреждений: %1.",
        "Сканаванне скончана, папярэджанняў: %1.",
    ]),
    ("message.db_updated", [
        "Database updated: %1 books from %2 files added or rescanned, %3 files removed",
        "База обновлена: %1 книг из %2 файлов добавлено или пересканировано, удалено файлов: %3",
        "База абноўлена: %1 кніг з %2 файлаў дададзена або перасканавана, выдалена файлаў: %3",
    ]),
    ("status.books_in_view", ["Books in view: %1", "Книг в списке: %1", "Кніг у спісе: %1"]),
    ("status.selected", ["Selected: %1", "Отмечено: %1", "Адзначана: %1"]),
    ("status.ready", ["Ready", "Готово", "Гатова"]),
    ("button.update_db", ["Update DB", "Обновить БД", "Абнавіць БД"]),
    ("button.update_db_tooltip", [
        "Scan the library folder for new or changed files and add them to the open database",
        "Найти в папке библиотеки новые или изменённые файлы и добавить их в открытую базу",
        "Знайсці ў тэчцы бібліятэкі новыя ці змененыя файлы і дадаць іх у адкрытую базу",
    ]),
    ("dialog.update_db", ["Update database", "Обновление базы данных", "Абнаўленне базы даных"]),
    ("update.retry_failed", [
        "Rescan files that had read errors",
        "Повторно сканировать файлы с ошибками чтения",
        "Паўторна сканаваць файлы з памылкамі чытання",
    ]),
    ("update.remove_missing", [
        "Remove books whose files no longer exist",
        "Удалить книги, файлов которых больше нет",
        "Выдаліць кнігі, файлаў якіх больш няма",
    ]),
    ("web.genre_text", ["Genre name", "Название жанра", "Назва жанру"]),
    ("filter.annotation", ["Annotation contains", "Аннотация содержит", "Анатацыя змяшчае"]),
    ("filter.keywords", ["Keywords contain", "Ключевые слова содержат", "Ключавыя словы змяшчаюць"]),
    ("filter.slow_tooltip", [
        "Searches every book (no index): press Enter to apply",
        "Поиск по всем книгам без индекса: нажмите Enter",
        "Пошук па ўсіх кнігах без індэкса: націсніце Enter",
    ]),
    ("filter.added_any", ["Added: any time", "Добавлены: когда угодно", "Дададзены: калі заўгодна"]),
    ("filter.added_7", ["Added: last 7 days", "Добавлены: за 7 дней", "Дададзены: за 7 дзён"]),
    ("filter.added_30", ["Added: last 30 days", "Добавлены: за 30 дней", "Дададзены: за 30 дзён"]),
    ("filter.added_90", ["Added: last 90 days", "Добавлены: за 90 дней", "Дададзены: за 90 дзён"]),
    ("filter.added_365", ["Added: last year", "Добавлены: за год", "Дададзены: за год"]),
    ("filter.librate_any", ["Librusec rating: any", "Оценка Либрусека: любая", "Адзнака Лібрусека: любая"]),
    ("filter.librate_min", ["Librusec %1 or more", "Либрусек %1 и выше", "Лібрусек %1 і вышэй"]),
    ("filter.read_opened", ["Opened in the app (history)", "Открытые в программе (история)", "Адкрытыя ў праграме (гісторыя)"]),
    ("filter.folder_any", ["All folders", "Все папки", "Усе папкі"]),
    ("filter.folder_tooltip", [
        "Only books in this folder of the collection (and its sub-folders)",
        "Только книги из этой папки коллекции (и её подпапок)",
        "Толькі кнігі з гэтай папкі калекцыі (і яе падпапак)",
    ]),
    ("filter.also_any", ["In any collection", "В любой коллекции", "У любой калекцыі"]),
    ("filter.also_yes", ["Also in another collection", "Есть и в другой коллекции", "Ёсць і ў іншай калекцыі"]),
    ("filter.also_no", ["Only in this collection", "Только в этой коллекции", "Толькі ў гэтай калекцыі"]),
    ("filter.also_tooltip", [
        "Books that another collection also has (same title and author, any format or edition)",
        "Книги, которые есть и в другой коллекции (то же название и автор, любой формат или издание)",
        "Кнігі, якія ёсць і ў іншай калекцыі (тая ж назва і аўтар, любы фармат ці выданне)",
    ]),
    ("filter.fulltext", ["Text inside books…", "Текст внутри книг…", "Тэкст унутры кніг…"]),
    ("web.fulltext_tooltip", [
        "Words from the books' text (PDF/DjVu text layer, the desktop app's full-text index). Press Enter to search.",
        "Слова из текста книг (текстовый слой PDF/DjVu, полнотекстовый индекс программы). Enter — искать.",
        "Словы з тэксту кніг (тэкставы слой PDF/DjVu, паўнатэкставы індэкс праграмы). Enter — шукаць.",
    ]),
    // --- web only ---
    ("web.folder", ["Folder", "Папка", "Тэчка"]),
    ("web.collections", ["Collections", "Коллекции", "Калекцыі"]),
    ("web.scan_progress", ["Scanning %1 / %2", "Сканирование %1 / %2", "Сканаванне %1 / %2"]),
    ("web.genre_other", ["Other", "Другое", "Іншае"]),
    ("web.genre_all_in", ["%1 — all", "%1 — все", "%1 — усе"]),
    ("web.search", ["Search", "Поиск", "Пошук"]),
    ("web.search_placeholder", [
        "Title, author or series",
        "Название, автор или серия",
        "Назва, аўтар або серыя",
    ]),
    ("web.series", ["Series", "Серия", "Серыя"]),
    ("web.filters", ["Filters", "Фильтры", "Фільтры"]),
    ("filter.more", ["More filters", "Ещё фильтры", "Яшчэ фільтры"]),
    ("web.all_languages", ["All languages", "Все языки", "Усе мовы"]),
    ("web.sort", ["Sort by", "Сортировка", "Сартаванне"]),
    ("web.order_asc", ["Ascending", "По возрастанию", "Па ўзрастанні"]),
    ("web.order_desc", ["Descending", "По убыванию", "Па змяншэнні"]),
    ("web.apply", ["Apply", "Применить", "Ужыць"]),
    ("web.reset", ["Reset", "Сбросить", "Скінуць"]),
    ("web.more", ["More…", "Ещё…", "Яшчэ…"]),
    ("web.no_results", ["No books found.", "Книги не найдены.", "Кнігі не знойдзены."]),
    ("web.download", ["Download .fb2", "Скачать .fb2", "Спампаваць .fb2"]),
    ("web.download_zip", ["Download .fb2.zip", "Скачать .fb2.zip", "Спампаваць .fb2.zip"]),
    ("web.download_selected", [
        "Download selected as zip",
        "Скачать отмеченные (zip)",
        "Спампаваць адзначаныя (zip)",
    ]),
    ("web.too_many_selected", [
        "Too many books selected (max %1).",
        "Отмечено слишком много книг (не больше %1).",
        "Адзначана занадта шмат кніг (не больш за %1).",
    ]),
    ("web.annotation", ["Annotation", "Аннотация", "Анатацыя"]),
    ("web.size", ["Size", "Размер", "Памер"]),
    ("web.keywords", ["Keywords", "Ключевые слова", "Ключавыя словы"]),
    ("web.duplicate_of", ["Duplicate of", "Дубликат книги", "Дублікат кнігі"]),
    ("web.back", ["Back to list", "Назад к списку", "Назад да спісу"]),
    ("web.not_found", ["Not found", "Не найдено", "Не знойдзена"]),
    ("web.login", ["Log in", "Войти", "Увайсці"]),
    ("web.logout", ["Log out", "Выйти", "Выйсці"]),
    ("web.password", ["Password", "Пароль", "Пароль"]),
    ("web.wrong_password", ["Wrong password.", "Неверный пароль.", "Няправільны пароль."]),
    ("web.update_running", [
        "An update is already running.",
        "Обновление уже выполняется.",
        "Абнаўленне ўжо выконваецца.",
    ]),
    ("web.update_failed", ["Update failed (exit code %1).", "Обновление не удалось (код %1).", "Абнаўленне не ўдалося (код %1)."]),
    ("web.update_idle", ["No update has run yet.", "Обновление ещё не запускалось.", "Абнаўленне яшчэ не запускалася."]),
    ("web.update_disabled", [
        "Updating is disabled: configure the libkeeper binary and a password.",
        "Обновление отключено: укажите программу libkeeper и пароль.",
        "Абнаўленне адключана: укажыце праграму libkeeper і пароль.",
    ]),
    ("web.update_start", ["Start update", "Начать обновление", "Пачаць абнаўленне"]),
    ("web.warnings", ["Warnings", "Предупреждения", "Папярэджанні"]),
    ("web.last_scan", ["Last scan: %1", "Последнее сканирование: %1", "Апошняе сканаванне: %1"]),
    ("web.opds", ["OPDS catalog", "OPDS-каталог", "OPDS-каталог"]),
    ("web.new_arrivals", ["New arrivals", "Новые поступления", "Новыя паступленні"]),
    ("web.by_author", ["By author", "По авторам", "Па аўтарах"]),
    ("web.by_genre", ["By genre", "По жанрам", "Па жанрах"]),
    ("web.by_series", ["By series", "По сериям", "Па серыях"]),
    ("web.books_count", ["%1 books", "Книг: %1", "Кніг: %1"]),
    // --- web only, schema v4 ---
    ("web.download_epub", ["Download .epub", "Скачать .epub", "Спампаваць .epub"]),
    ("web.cover", ["Cover", "Обложка", "Вокладка"]),
    ("web.librusec", ["Librusec page", "Страница на Либрусеке", "Старонка на Librusec"]),
    ("web.lib_rate", ["Librusec rating", "Оценка Либрусека", "Адзнака Librusec"]),
    ("web.my_rating", ["My rating", "Моя оценка", "Мая адзнака"]),
    ("web.read_status", ["Read status", "Прочитано", "Прачытана"]),
    ("web.read_yes", ["Read", "Прочитано", "Прачытана"]),
    ("web.read_on", ["Read on %1", "Прочитано %1", "Прачытана %1"]),
    ("web.unread", ["Not read", "Не прочитано", "Не прачытана"]),
    ("web.read_any", ["Read and unread", "Прочитанные и нет", "Прачытаныя і не"]),
    ("web.review", ["Review", "Отзыв", "Водгук"]),
    ("web.groups", ["Groups", "Группы", "Групы"]),
    ("web.group", ["Group", "Группа", "Група"]),
    ("web.group_all", ["All groups", "Все группы", "Усе групы"]),
    ("web.favorites", ["Favorites", "Избранное", "Абранае"]),
    ("web.no_groups", [
        "No groups yet. Groups are created in the desktop app.",
        "Групп пока нет. Группы создаются в настольном приложении.",
        "Груп пакуль няма. Групы ствараюцца ў настольнай праграме.",
    ]),
    ("web.rating_min", ["My rating from", "Моя оценка от", "Мая адзнака ад"]),
    ("web.rating_any", ["Any rating", "Любая оценка", "Любая адзнака"]),
    ("web.format", ["Format", "Формат", "Фармат"]),
    ("web.all_formats", ["All formats", "Все форматы", "Усе фарматы"]),
    ("web.download_as", ["Download .%1", "Скачать .%1", "Спампаваць .%1"]),
    ("web.pages", ["Pages", "Страниц", "Старонак"]),
    // --- export list ---
    ("web.export_list", ["Export list", "Список экспорта", "Спіс экспарту"]),
    ("web.export_list_n", ["Export list (%1)", "Список экспорта (%1)", "Спіс экспарту (%1)"]),
    ("web.export_add", ["Add to export list", "Добавить в список экспорта", "Дадаць у спіс экспарту"]),
    ("web.export_added", ["In the export list", "В списке экспорта", "У спісе экспарту"]),
    ("web.export_empty", [
        "The list is empty. Tick books in the search results and press “Add to export list”, or use the button on a book's page.",
        "Список пуст. Отметьте книги в результатах поиска и нажмите «Добавить в список экспорта» или воспользуйтесь кнопкой на странице книги.",
        "Спіс пусты. Адзначце кнігі ў выніках пошуку і націсніце «Дадаць у спіс экспарту» або скарыстайцеся кнопкай на старонцы кнігі.",
    ]),
    ("web.export_books", ["%1 books in the list", "Книг в списке: %1", "Кніг у спісе: %1"]),
    ("web.export_format", ["Format", "Формат", "Фармат"]),
    ("web.export_original", ["As they are (no converting)", "Как есть (без конвертации)", "Як ёсць (без канвертавання)"]),
    ("web.export_convert_hint", [
        "Books are converted from their EPUB or FB2 file; a format a book already has is taken as it is; books without EPUB or FB2 go as they are.",
        "Книги конвертируются из EPUB или FB2; формат, который у книги уже есть, берётся как есть; книги без EPUB и FB2 идут как есть.",
        "Кнігі канвертуюцца з EPUB або FB2; фармат, які ў кнігі ўжо ёсць, бярэцца як ёсць; кнігі без EPUB і FB2 ідуць як ёсць.",
    ]),
    ("web.export_zip", ["One ZIP archive", "Одним ZIP-архивом", "Адным ZIP-архівам"]),
    ("web.export_zip_hint", [
        "Without it every book is downloaded as a separate file; the browser may ask to allow several downloads.",
        "Без него каждая книга скачивается отдельным файлом; браузер может спросить разрешение на несколько загрузок.",
        "Без яго кожная кніга спампоўваецца асобным файлам; браўзер можа спытаць дазвол на некалькі спамповак.",
    ]),
    ("web.export_go", ["Export", "Экспортировать", "Экспартаваць"]),
    ("web.export_preparing", [
        "Preparing the archive… (converting takes a few seconds per book)",
        "Готовится архив… (конвертация — несколько секунд на книгу)",
        "Рыхтуецца архіў… (канвертаванне — некалькі секунд на кнігу)",
    ]),
    ("web.export_progress", ["Downloading %1 of %2…", "Скачивается %1 из %2…", "Спампоўваецца %1 з %2…"]),
    ("web.export_done", ["Done: %1 files.", "Готово: файлов — %1.", "Гатова: файлаў — %1."]),
    ("web.export_remove", ["Remove", "Убрать", "Прыбраць"]),
    ("web.export_clear", ["Clear the list", "Очистить список", "Ачысціць спіс"]),
    // --- converting and Send to Kindle ---
    ("kindle.send", ["Send to Kindle", "Отправить на Kindle", "Адправіць на Kindle"]),
    ("kindle.address", ["Kindle address", "Адрес Kindle", "Адрас Kindle"]),
    ("web.convert", ["Convert to", "Конвертировать в", "Канвертаваць у"]),
    ("web.convert_hint", [
        "Converted from the book's EPUB or FB2 by LibKeeper's converter; takes a few seconds.",
        "Конвертируется из EPUB или FB2 книги конвертером LibKeeper; занимает несколько секунд.",
        "Канвертуецца з EPUB або FB2 кнігі канвертарам LibKeeper; займае некалькі секунд.",
    ]),
    ("web.sending", ["Sending…", "Отправка…", "Адпраўка…"]),
    ("web.kindle_sent", [
        "Sent to %1. The book appears on the Kindle in a few minutes.",
        "Отправлено на %1. Книга появится на Kindle через несколько минут.",
        "Адпраўлена на %1. Кніга з’явіцца на Kindle праз некалькі хвілін.",
    ]),
    ("web.kindle_failed", ["Not sent: %1", "Не отправлено: %1", "Не адпраўлена: %1"]),
    ("web.kindle_epub", ["EPUB for Kindle", "EPUB для Kindle", "EPUB для Kindle"]),
    ("web.kindle_upload", ["Amazon's upload page", "Страница загрузки Amazon", "Старонка загрузкі Amazon"]),
    ("web.kindle_upload_hint", [
        "Download the EPUB prepared for Kindle (hyphenation, page numbers, contents) and upload it on Amazon's Send to Kindle page.",
        "Скачайте EPUB, подготовленный для Kindle (переносы, номера страниц, содержание), и загрузите его на странице Send to Kindle от Amazon.",
        "Спампуйце EPUB, падрыхтаваны для Kindle (пераносы, нумары старонак, змест), і загрузіце яго на старонцы Send to Kindle ад Amazon.",
    ]),
    ("web.device_copy", ["Copy to reader", "Скопировать на ридер", "Скапіяваць на чытанку"]),
    ("web.device_change", ["choose another", "выбрать другой", "выбраць іншую"]),
    ("web.device_pick_hint", [
        "Copies to an e-reader connected to this computer: choose its drive (or its books folder, on a Kindle \"documents\"), or drop the drive here.",
        "Копирует на ридер, подключённый к этому компьютеру: выберите его диск (или папку с книгами, на Kindle «documents») или перетащите диск сюда.",
        "Капіюе на чытанку, падключаную да гэтага камп’ютара: выберыце яе дыск (або папку з кнігамі, на Kindle «documents») або перацягніце дыск сюды.",
    ]),
    ("web.device_kind", ["Reader type", "Тип ридера", "Тып чытанкі"]),
    ("web.device_other", ["Other (files as they are)", "Другой (файлы как есть)", "Іншая (файлы як ёсць)"]),
    ("web.device_copying", ["Copying %1 of %2…", "Копирование %1 из %2…", "Капіяванне %1 з %2…"]),
    ("web.device_done", ["Copied to %1: %2.", "Скопировано на %1: %2.", "Скапіявана на %1: %2."]),
    ("web.device_skipped", [
        "No format %1 reads: %2.",
        "Нет формата, который читает %1: %2.",
        "Няма фармату, які чытае %1: %2.",
    ]),
    ("web.device_failed", ["Not copied: %1", "Не скопировано: %1", "Не скапіявана: %1"]),
    ("web.device_gone", [
        "The reader is not connected. Connect it, or choose it again.",
        "Ридер не подключён. Подключите его или выберите заново.",
        "Чытанка не падключаная. Падключыце яе або выберыце нанова.",
    ]),
    ("web.device_select", ["Select books first.", "Сначала отметьте книги.", "Спачатку адзначце кнігі."]),
    ("web.device_need_https", [
        "Copying to a connected e-reader works in Chrome or Edge on a computer, when the page is opened over HTTPS or at localhost.",
        "Копирование на подключённый ридер работает в Chrome или Edge на компьютере, если страница открыта по HTTPS или через localhost.",
        "Капіяванне на падключаную чытанку працуе ў Chrome або Edge на камп’ютары, калі старонка адкрытая праз HTTPS або localhost.",
    ]),
    ("web.device_need_browser", [
        "Copying to a connected e-reader works in Chrome or Edge on a computer.",
        "Копирование на подключённый ридер работает в Chrome или Edge на компьютере.",
        "Капіяванне на падключаную чытанку працуе ў Chrome або Edge на камп’ютары.",
    ]),
];

/// All (key, [en, ru, be]) rows. Keys outside `web.*` are copies of src/text_catalog.cpp.
pub fn entries() -> &'static [(&'static str, [&'static str; 3])] {
    STRINGS
}

fn table() -> &'static HashMap<&'static str, [&'static str; 3]> {
    static T: OnceLock<HashMap<&'static str, [&'static str; 3]>> = OnceLock::new();
    T.get_or_init(|| STRINGS.iter().copied().collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn all_keys_unique_and_present() {
        assert_eq!(table().len(), STRINGS.len(), "duplicate keys");
        for (k, v) in STRINGS {
            assert!(v.iter().all(|s| !s.is_empty()), "{k} has empty translation");
        }
        assert_eq!(Lang::Ru.tf("status.books_in_view", &["5"]), "Книг в списке: 5");
    }
}
