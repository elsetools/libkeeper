#include "genre_catalog.h"

#include <QHash>

#include <iterator>

namespace {

enum class Category {
    Sf,
    Net,
    Detective,
    Prose,
    Love,
    Adventure,
    Children,
    Poetry,
    Antique,
    Science,
    Computers,
    Reference,
    Nonfiction,
    Religion,
    Humor,
    Home,
    Business,
    Military,
    Art,
    Other,
};

struct Names {
    const char16_t *en;
    const char16_t *ru;
    const char16_t *be;
};

struct CategoryRow {
    Category category;
    Names names;
};

constexpr CategoryRow kCategories[] = {
    {Category::Sf, {u"Science fiction & fantasy", u"Фантастика и фэнтези", u"Фантастыка і фэнтэзі"}},
    {Category::Net, {u"Web fiction & fan fiction", u"Сетевая литература и фанфики", u"Сеціўная літаратура і фанфікі"}},
    {Category::Detective, {u"Mysteries & thrillers", u"Детективы и триллеры", u"Дэтэктывы і трылеры"}},
    {Category::Prose, {u"Prose", u"Проза", u"Проза"}},
    {Category::Love, {u"Romance", u"Любовные романы", u"Любоўныя раманы"}},
    {Category::Adventure, {u"Adventure", u"Приключения", u"Прыгоды"}},
    {Category::Children, {u"Children & young adult", u"Детская литература", u"Дзіцячая літаратура"}},
    {Category::Poetry, {u"Poetry & drama", u"Поэзия и драматургия", u"Паэзія і драматургія"}},
    {Category::Antique, {u"Ancient literature & folklore", u"Старинная литература и фольклор", u"Старажытная літаратура і фальклор"}},
    {Category::Science, {u"Science & education", u"Наука, образование", u"Навука, адукацыя"}},
    {Category::Computers, {u"Computers & internet", u"Компьютеры и интернет", u"Камп'ютары і інтэрнэт"}},
    {Category::Reference, {u"Reference", u"Справочная литература", u"Даведачная літаратура"}},
    {Category::Nonfiction, {u"Nonfiction", u"Документальная литература", u"Дакументальная літаратура"}},
    {Category::Religion, {u"Religion & spirituality", u"Религия и духовность", u"Рэлігія і духоўнасць"}},
    {Category::Humor, {u"Humor", u"Юмор", u"Гумар"}},
    {Category::Home, {u"Home & family", u"Дом и семья", u"Дом і сям'я"}},
    {Category::Business, {u"Economics & business", u"Экономика и бизнес", u"Эканоміка і бізнес"}},
    {Category::Military, {u"Military", u"Военное дело", u"Ваенная справа"}},
    {Category::Art, {u"Art & culture", u"Искусство и культура", u"Мастацтва і культура"}},
    {Category::Other, {u"Other", u"Прочее", u"Іншае"}},
};

struct GenreRow {
    const char16_t *code;
    Category category;
    const char16_t *en;
    const char16_t *ru;
    const char16_t *be;
};

using C = Category;

// Canonical genre table, grouped by category. Order here is the order of knownCodes().
constexpr GenreRow kGenres[] = {
    // --- Science fiction & fantasy ---
    {u"sf", C::Sf, u"Science fiction", u"Научная фантастика", u"Навуковая фантастыка"},
    {u"sf_all", C::Sf, u"Science fiction (general)", u"Фантастика", u"Фантастыка"},
    {u"nsf", C::Sf, u"Hard science fiction", u"Научная фантастика (твёрдая)", u"Навуковая фантастыка (цвёрдая)"},
    {u"sf_action", C::Sf, u"Action SF", u"Боевая фантастика", u"Баявая фантастыка"},
    {u"sf_heroic", C::Sf, u"Heroic fantasy", u"Героическая фантастика", u"Гераічная фантастыка"},
    {u"sf_epic", C::Sf, u"Epic fantasy", u"Эпическая фантастика", u"Эпічная фантастыка"},
    {u"sf_history", C::Sf, u"Alternate history", u"Альтернативная история", u"Альтэрнатыўная гісторыя"},
    {u"popadanec", C::Sf, u"Isekai / time travellers", u"Попаданцы", u"Пападанцы"},
    {u"hronoopera", C::Sf, u"Chrono-opera", u"Хроноопера", u"Хронаопера"},
    {u"sf_space", C::Sf, u"Space fiction", u"Космическая фантастика", u"Касмічная фантастыка"},
    {u"sf_space_opera", C::Sf, u"Space opera", u"Космоопера", u"Касмічная опера"},
    {u"sf_social", C::Sf, u"Social SF", u"Социально-психологическая фантастика", u"Сацыяльна-псіхалагічная фантастыка"},
    {u"sf_detective", C::Sf, u"SF mystery", u"Детективная фантастика", u"Дэтэктыўная фантастыка"},
    {u"sf_cyberpunk", C::Sf, u"Cyberpunk", u"Киберпанк", u"Кіберпанк"},
    {u"sf_stimpank", C::Sf, u"Steampunk", u"Стимпанк", u"Стымпанк"},
    {u"sf_postapocalyptic", C::Sf, u"Post-apocalyptic", u"Постапокалипсис", u"Постапакаліпсіс"},
    {u"sf_litrpg", C::Sf, u"LitRPG", u"ЛитРПГ", u"ЛітРПГ"},
    {u"sf_humor", C::Sf, u"Humorous SF", u"Юмористическая фантастика", u"Гумарыстычная фантастыка"},
    {u"sf_irony", C::Sf, u"Ironic SF", u"Ироническая фантастика", u"Іранічная фантастыка"},
    {u"sf_horror", C::Sf, u"Horror", u"Ужасы", u"Жахі"},
    {u"sf_mystic", C::Sf, u"Mysticism", u"Мистика", u"Містыка"},
    {u"sf_fantasy", C::Sf, u"Fantasy", u"Фэнтези", u"Фэнтэзі"},
    {u"sf_fantasy_city", C::Sf, u"Urban fantasy", u"Городское фэнтези", u"Гарадское фэнтэзі"},
    {u"historical_fantasy", C::Sf, u"Historical fantasy", u"Историческое фэнтези", u"Гістарычнае фэнтэзі"},
    {u"fantasy_fight", C::Sf, u"Battle fantasy", u"Боевое фэнтези", u"Баявое фэнтэзі"},
    {u"humor_fantasy", C::Sf, u"Humorous fantasy", u"Юмористическое фэнтези", u"Гумарыстычнае фэнтэзі"},
    {u"sf_fantasy_irony", C::Sf, u"Ironic fantasy", u"Ироническое фэнтези", u"Іранічнае фэнтэзі"},
    {u"russian_fantasy", C::Sf, u"Slavic fantasy", u"Славянское фэнтези", u"Славянскае фэнтэзі"},
    {u"sf_technofantasy", C::Sf, u"Technofantasy", u"Технофэнтези", u"Тэхнафэнтэзі"},
    {u"fairy_fantasy", C::Sf, u"Fairy-tale fantasy", u"Сказочная фантастика", u"Казачная фантастыка"},
    {u"dragon_fantasy", C::Sf, u"Dragon fantasy", u"Фэнтези про драконов", u"Фэнтэзі пра драконаў"},
    {u"magician_book", C::Sf, u"Books about wizards", u"Книги про волшебников", u"Кнігі пра чараўнікоў"},
    {u"vampire_book", C::Sf, u"Vampire fiction", u"Книги про вампиров", u"Кнігі пра вампіраў"},
    {u"foreign_fantasy", C::Sf, u"Foreign fantasy", u"Зарубежное фэнтези", u"Замежнае фэнтэзі"},
    {u"foreign_sf", C::Sf, u"Foreign science fiction", u"Зарубежная фантастика", u"Замежная фантастыка"},
    {u"sf_etc", C::Sf, u"Science fiction: other", u"Фантастика: прочее", u"Фантастыка: іншае"},

    // --- Web fiction & fan fiction ---
    {u"network_literature", C::Net, u"Web fiction", u"Самиздат, сетевая литература", u"Самвыдат, сеціўная літаратура"},
    {u"samizdat", C::Net, u"Self-published", u"Самиздат", u"Самвыдат"},
    {u"beginning_authors", C::Net, u"New authors", u"Начинающие авторы", u"Аўтары-пачаткоўцы"},
    {u"fanfiction", C::Net, u"Fan fiction", u"Фанфик", u"Фанфік"},
    {u"slash", C::Net, u"Slash", u"Слэш", u"Слэш"},
    {u"unfinished", C::Net, u"Unfinished", u"Недописанное", u"Недапісанае"},

    // --- Mysteries & thrillers ---
    {u"detective", C::Detective, u"Mystery", u"Детективы", u"Дэтэктывы"},
    {u"det_all", C::Detective, u"Mystery (general)", u"Детективы: прочее", u"Дэтэктывы: іншае"},
    {u"det_classic", C::Detective, u"Classic mystery", u"Классический детектив", u"Класічны дэтэктыў"},
    {u"det_police", C::Detective, u"Police procedural", u"Полицейский детектив", u"Паліцэйскі дэтэктыў"},
    {u"det_action", C::Detective, u"Action", u"Боевик", u"Баявік"},
    {u"det_irony", C::Detective, u"Ironic mystery", u"Иронический детектив", u"Іранічны дэтэктыў"},
    {u"det_cozy", C::Detective, u"Cozy mystery", u"Дамский детективный роман", u"Жаночы дэтэктыўны раман"},
    {u"det_history", C::Detective, u"Historical mystery", u"Исторический детектив", u"Гістарычны дэтэктыў"},
    {u"det_espionage", C::Detective, u"Spy fiction", u"Шпионский детектив", u"Шпіёнскі дэтэктыў"},
    {u"det_crime", C::Detective, u"Crime fiction", u"Криминальный детектив", u"Крымінальны дэтэктыў"},
    {u"det_political", C::Detective, u"Political thriller", u"Политический детектив", u"Палітычны дэтэктыў"},
    {u"det_maniac", C::Detective, u"Serial killers", u"Маньяки", u"Маньякі"},
    {u"det_hard", C::Detective, u"Hardboiled", u"Крутой детектив", u"Круты дэтэктыў"},
    {u"det_su", C::Detective, u"Soviet mystery", u"Советский детектив", u"Савецкі дэтэктыў"},
    {u"thriller", C::Detective, u"Thriller", u"Триллер", u"Трылер"},
    {u"thriller_psychology", C::Detective, u"Psychological thriller", u"Психологический триллер", u"Псіхалагічны трылер"},
    {u"thriller_legal", C::Detective, u"Legal thriller", u"Юридический триллер", u"Юрыдычны трылер"},
    {u"thriller_medical", C::Detective, u"Medical thriller", u"Медицинский триллер", u"Медыцынскі трылер"},
    {u"thriller_techno", C::Detective, u"Techno-thriller", u"Техно триллер", u"Тэхнатрылер"},
    {u"thriller_mystery", C::Detective, u"Supernatural thriller", u"Мистический триллер", u"Містычны трылер"},
    {u"foreign_detective", C::Detective, u"Foreign mystery", u"Зарубежный детектив", u"Замежны дэтэктыў"},

    // --- Prose ---
    {u"prose", C::Prose, u"Prose", u"Проза", u"Проза"},
    {u"literature", C::Prose, u"Fiction", u"Художественная литература", u"Мастацкая літаратура"},
    {u"prose_contemporary", C::Prose, u"Contemporary prose", u"Современная проза", u"Сучасная проза"},
    {u"russian_contemporary", C::Prose, u"Contemporary Russian prose", u"Современная русская литература", u"Сучасная руская літаратура"},
    {u"prose_classic", C::Prose, u"Classic prose", u"Классическая проза", u"Класічная проза"},
    {u"literature_classics", C::Prose, u"Classic literature", u"Классическая литература", u"Класічная літаратура"},
    {u"prose_rus_classic", C::Prose, u"Russian classic prose", u"Русская классическая проза", u"Руская класічная проза"},
    {u"prose_su_classics", C::Prose, u"Soviet classic prose", u"Советская классическая проза", u"Савецкая класічная проза"},
    {u"literature_su_classics", C::Prose, u"Soviet literature", u"Советская литература", u"Савецкая літаратура"},
    {u"literature_18", C::Prose, u"18th-century literature", u"Литература XVIII века", u"Літаратура XVIII стагоддзя"},
    {u"literature_19", C::Prose, u"19th-century literature", u"Литература XIX века", u"Літаратура XIX стагоддзя"},
    {u"literature_20", C::Prose, u"20th-century literature", u"Литература XX века", u"Літаратура XX стагоддзя"},
    {u"prose_history", C::Prose, u"Historical fiction", u"Историческая проза", u"Гістарычная проза"},
    {u"prose_military", C::Prose, u"War fiction", u"Проза о войне", u"Проза пра вайну"},
    {u"prose_counter", C::Prose, u"Counterculture", u"Контркультура", u"Контркультура"},
    {u"prose_magic", C::Prose, u"Magic realism", u"Магический реализм", u"Магічны рэалізм"},
    {u"prose_abs", C::Prose, u"Absurdist prose", u"Фантасмагория, абсурдистская проза", u"Фантасмагорыя, абсурдысцкая проза"},
    {u"prose_neformatny", C::Prose, u"Experimental prose", u"Экспериментальная, неформатная проза", u"Эксперыментальная, нефарматная проза"},
    {u"prose_sentimental", C::Prose, u"Sentimental prose", u"Сентиментальная проза", u"Сентыментальная проза"},
    {u"prose_game", C::Prose, u"Game fiction", u"Игровая проза", u"Гульнявая проза"},
    {u"family", C::Prose, u"Family saga", u"Семейный роман", u"Сямейны раман"},
    {u"gothic_novel", C::Prose, u"Gothic novel", u"Готический роман", u"Гатычны раман"},
    {u"epistolary_fiction", C::Prose, u"Epistolary fiction", u"Эпистолярная проза", u"Эпісталярная проза"},
    {u"modern_tale", C::Prose, u"Modern fairy tale", u"Современная сказка", u"Сучасная казка"},
    {u"dissident", C::Prose, u"Dissident literature", u"Диссидентская литература", u"Дысідэнцкая літаратура"},
    {u"roman", C::Prose, u"Novel", u"Роман", u"Раман"},
    {u"great_story", C::Prose, u"Novella", u"Повесть", u"Аповесць"},
    {u"story", C::Prose, u"Short fiction", u"Малая проза", u"Малая проза"},
    {u"short_story", C::Prose, u"Short stories", u"Рассказ", u"Апавяданне"},
    {u"literature_short", C::Prose, u"Short literary forms", u"Малые литературные формы", u"Малыя літаратурныя формы"},
    {u"narrative", C::Prose, u"Narrative", u"Повествование", u"Аповед"},
    {u"essay", C::Prose, u"Essay", u"Эссе", u"Эсэ"},
    {u"sketch", C::Prose, u"Sketches", u"Очерк", u"Нарыс"},
    {u"notes", C::Prose, u"Notes & diaries", u"Записки", u"Нататкі"},
    {u"foreign_prose", C::Prose, u"Foreign prose", u"Зарубежная проза", u"Замежная проза"},
    {u"foreign_contemporary", C::Prose, u"Foreign contemporary prose", u"Зарубежная современная проза", u"Замежная сучасная проза"},

    // --- Romance ---
    {u"love", C::Love, u"Romance", u"Любовные романы", u"Любоўныя раманы"},
    {u"love_all", C::Love, u"Romance (general)", u"Любовные романы: прочее", u"Любоўныя раманы: іншае"},
    {u"love_contemporary", C::Love, u"Contemporary romance", u"Современные любовные романы", u"Сучасныя любоўныя раманы"},
    {u"love_history", C::Love, u"Historical romance", u"Исторические любовные романы", u"Гістарычныя любоўныя раманы"},
    {u"love_detective", C::Love, u"Romantic suspense", u"Остросюжетные любовные романы", u"Вострасюжэтныя любоўныя раманы"},
    {u"love_short", C::Love, u"Short romance", u"Короткие любовные романы", u"Кароткія любоўныя раманы"},
    {u"love_sf", C::Love, u"Romantic SF", u"Любовная фантастика", u"Любоўная фантастыка"},
    {u"love_fantasy", C::Love, u"Romantic fantasy", u"Любовное фэнтези", u"Любоўнае фэнтэзі"},
    {u"love_erotica", C::Love, u"Erotica", u"Эротика", u"Эротыка"},
    {u"love_hard", C::Love, u"Adult fiction", u"Порно", u"Порна"},
    {u"foreign_love", C::Love, u"Foreign romance", u"Зарубежные любовные романы", u"Замежныя любоўныя раманы"},

    // --- Adventure ---
    {u"adventure", C::Adventure, u"Adventure: other", u"Приключения: прочее", u"Прыгоды: іншае"},
    {u"adv_all", C::Adventure, u"Adventure", u"Приключения", u"Прыгоды"},
    {u"adv_history", C::Adventure, u"Historical adventure", u"Исторические приключения", u"Гістарычныя прыгоды"},
    {u"adv_modern", C::Adventure, u"Contemporary adventure", u"Современные приключения", u"Сучасныя прыгоды"},
    {u"adv_story", C::Adventure, u"Picaresque novel", u"Авантюрный роман", u"Авантурны раман"},
    {u"adv_maritime", C::Adventure, u"Sea adventure", u"Морские приключения", u"Марскія прыгоды"},
    {u"adv_western", C::Adventure, u"Western", u"Вестерн", u"Вестэрн"},
    {u"adv_indian", C::Adventure, u"Native American adventure", u"Приключения про индейцев", u"Прыгоды пра індзейцаў"},
    {u"adv_geo", C::Adventure, u"Travel & geography", u"Путешествия и география", u"Падарожжы і геаграфія"},
    {u"adv_animal", C::Adventure, u"Nature & animals", u"Природа и животные", u"Прырода і жывёлы"},
    {u"foreign_adventure", C::Adventure, u"Foreign adventure", u"Зарубежные приключения", u"Замежныя прыгоды"},

    // --- Children & young adult ---
    {u"children", C::Children, u"Children's: other", u"Детская литература: прочее", u"Дзіцячая літаратура: іншае"},
    {u"child_prose", C::Children, u"Children's prose", u"Детская проза", u"Дзіцячая проза"},
    {u"child_classical", C::Children, u"Classic children's books", u"Классическая детская литература", u"Класічная дзіцячая літаратура"},
    {u"child_tale", C::Children, u"Fairy tales", u"Сказка", u"Казка"},
    {u"child_tale_rus", C::Children, u"Russian fairy tales", u"Русские сказки", u"Рускія казкі"},
    {u"child_verse", C::Children, u"Children's verse", u"Детские стихи", u"Дзіцячыя вершы"},
    {u"child_sf", C::Children, u"Children's SF", u"Детская фантастика", u"Дзіцячая фантастыка"},
    {u"child_det", C::Children, u"Children's mystery", u"Детские остросюжетные", u"Дзіцячыя вострасюжэтныя"},
    {u"child_adv", C::Children, u"Children's adventure", u"Детские приключения", u"Дзіцячыя прыгоды"},
    {u"child_education", C::Children, u"Children's educational", u"Детская образовательная литература", u"Дзіцячая адукацыйная літаратура"},
    {u"child_4", C::Children, u"Books for toddlers", u"Книги для малышей", u"Кнігі для малых"},
    {u"ya", C::Children, u"Young adult", u"Подростковая литература", u"Літаратура для падлеткаў"},
    {u"foreign_children", C::Children, u"Foreign children's books", u"Зарубежная детская литература", u"Замежная дзіцячая літаратура"},

    // --- Poetry & drama ---
    {u"poetry", C::Poetry, u"Poetry", u"Поэзия", u"Паэзія"},
    {u"lyrics", C::Poetry, u"Lyric poetry", u"Лирика", u"Лірыка"},
    {u"poetry_modern", C::Poetry, u"Modern poetry", u"Современная поэзия", u"Сучасная паэзія"},
    {u"poetry_rus_classical", C::Poetry, u"Russian classic poetry", u"Классическая русская поэзия", u"Класічная руская паэзія"},
    {u"poetry_rus_modern", C::Poetry, u"Modern Russian poetry", u"Современная русская поэзия", u"Сучасная руская паэзія"},
    {u"poetry_for_classical", C::Poetry, u"Foreign classic poetry", u"Классическая зарубежная поэзия", u"Класічная замежная паэзія"},
    {u"poetry_for_modern", C::Poetry, u"Modern foreign poetry", u"Современная зарубежная поэзия", u"Сучасная замежная паэзія"},
    {u"poetry_east", C::Poetry, u"Eastern poetry", u"Поэзия Востока", u"Паэзія Усходу"},
    {u"epic_poetry", C::Poetry, u"Epic poetry", u"Эпическая поэзия", u"Эпічная паэзія"},
    {u"song_poetry", C::Poetry, u"Song lyrics", u"Песенная поэзия", u"Песенная паэзія"},
    {u"in_verse", C::Poetry, u"Works in verse", u"Произведения в стихах", u"Творы ў вершах"},
    {u"foreign_poetry", C::Poetry, u"Foreign poetry", u"Зарубежная поэзия", u"Замежная паэзія"},
    {u"dramaturgy", C::Poetry, u"Drama", u"Драматургия", u"Драматургія"},
    {u"drama", C::Poetry, u"Drama (play)", u"Драма", u"Драма"},
    {u"comedy", C::Poetry, u"Comedy", u"Комедия", u"Камедыя"},
    {u"tragedy", C::Poetry, u"Tragedy", u"Трагедия", u"Трагедыя"},
    {u"mystery", C::Poetry, u"Mystery play", u"Мистерия", u"Містэрыя"},
    {u"extravaganza", C::Poetry, u"Extravaganza", u"Феерия", u"Феерыя"},
    {u"vaudeville", C::Poetry, u"Vaudeville", u"Водевиль", u"Вадэвіль"},
    {u"screenplays", C::Poetry, u"Screenplays", u"Киносценарии", u"Кінасцэнарыі"},
    {u"scenarios", C::Poetry, u"Scripts", u"Сценарии", u"Сцэнарыі"},
    {u"foreign_dramaturgy", C::Poetry, u"Foreign drama", u"Зарубежная драматургия", u"Замежная драматургія"},

    // --- Ancient literature & folklore ---
    {u"antique", C::Antique, u"Ancient literature: other", u"Старинная литература: прочее", u"Старажытная літаратура: іншае"},
    {u"antique_ant", C::Antique, u"Classical antiquity", u"Античная литература", u"Антычная літаратура"},
    {u"antique_european", C::Antique, u"Old European literature", u"Европейская старинная литература", u"Еўрапейская старажытная літаратура"},
    {u"antique_russian", C::Antique, u"Old Russian literature", u"Древнерусская литература", u"Старажытнаруская літаратура"},
    {u"antique_east", C::Antique, u"Ancient Eastern literature", u"Древневосточная литература", u"Старажытнаўсходняя літаратура"},
    {u"antique_myths", C::Antique, u"Myths, legends, epics", u"Мифы. Легенды. Эпос", u"Міфы. Легенды. Эпас"},
    {u"epic", C::Antique, u"Epic", u"Эпос", u"Эпас"},
    {u"sagas", C::Antique, u"Sagas", u"Саги", u"Сагі"},
    {u"folklore", C::Antique, u"Folklore", u"Фольклор", u"Фальклор"},
    {u"folk_tale", C::Antique, u"Folk tales", u"Народные сказки", u"Народныя казкі"},
    {u"folk_songs", C::Antique, u"Folk songs", u"Народные песни", u"Народныя песні"},
    {u"aphorisms", C::Antique, u"Aphorisms", u"Афоризмы", u"Афарызмы"},
    {u"aphorism_quote", C::Antique, u"Aphorisms & quotes", u"Афоризмы и цитаты", u"Афарызмы і цытаты"},
    {u"foreign_antique", C::Antique, u"Foreign ancient literature", u"Зарубежная старинная литература", u"Замежная старажытная літаратура"},

    // --- Science & education ---
    {u"science", C::Science, u"Science: other", u"Научная литература: прочее", u"Навуковая літаратура: іншае"},
    {u"sci_popular", C::Science, u"Popular science", u"Научно-популярная литература", u"Навукова-папулярная літаратура"},
    {u"sci_history", C::Science, u"History", u"История", u"Гісторыя"},
    {u"equ_history", C::Science, u"History of technology", u"История техники", u"Гісторыя тэхнікі"},
    {u"sci_psychology", C::Science, u"Psychology", u"Психология", u"Псіхалогія"},
    {u"psy_generic", C::Science, u"General psychology", u"Общая психология", u"Агульная псіхалогія"},
    {u"psy_personal", C::Science, u"Personality psychology", u"Психология личности", u"Псіхалогія асобы"},
    {u"psy_social", C::Science, u"Social psychology", u"Социальная психология", u"Сацыяльная псіхалогія"},
    {u"psy_childs", C::Science, u"Child psychology", u"Детская психология", u"Дзіцячая псіхалогія"},
    {u"psy_sex_and_family", C::Science, u"Sex & family psychology", u"Секс и семейная психология", u"Сэкс і сямейная псіхалогія"},
    {u"psy_theraphy", C::Science, u"Psychotherapy & counseling", u"Психотерапия и консультирование", u"Псіхатэрапія і кансультаванне"},
    {u"psy_classic", C::Science, u"Classics of psychology", u"Классики психологии", u"Класікі псіхалогіі"},
    {u"foreign_psychology", C::Science, u"Foreign psychology", u"Зарубежная психология", u"Замежная псіхалогія"},
    {u"sci_philosophy", C::Science, u"Philosophy", u"Философия", u"Філасофія"},
    {u"sci_culture", C::Science, u"Cultural studies", u"Культурология", u"Культуралогія"},
    {u"sci_religion", C::Science, u"Religious studies", u"Религиоведение", u"Рэлігіязнаўства"},
    {u"sci_politics", C::Science, u"Politics", u"Политика", u"Палітыка"},
    {u"sci_state", C::Science, u"State & law", u"Государство и право", u"Дзяржава і права"},
    {u"sci_juris", C::Science, u"Law", u"Юриспруденция", u"Юрыспрудэнцыя"},
    {u"sci_social_studies", C::Science, u"Social studies", u"Обществознание", u"Грамадазнаўства"},
    {u"sociology_book", C::Science, u"Sociology", u"Социология", u"Сацыялогія"},
    {u"sci_economy", C::Science, u"Economics (science)", u"Экономика", u"Эканоміка"},
    {u"sci_business", C::Science, u"Business literature", u"Деловая литература", u"Дзелавая літаратура"},
    {u"sci_linguistic", C::Science, u"Linguistics", u"Языкознание", u"Мовазнаўства"},
    {u"sci_philology", C::Science, u"Literary studies", u"Литературоведение", u"Літаратуразнаўства"},
    {u"foreign_language", C::Science, u"Foreign languages", u"Иностранные языки", u"Замежныя мовы"},
    {u"sci_pedagogy", C::Science, u"Pedagogy", u"Педагогика", u"Педагогіка"},
    {u"pedagogy_book", C::Science, u"Pedagogy (books)", u"Книги по педагогике", u"Кнігі па педагогіцы"},
    {u"sci_oriental", C::Science, u"Oriental studies", u"Востоковедение", u"Усходазнаўства"},
    {u"sci_medicine", C::Science, u"Medicine", u"Медицина", u"Медыцына"},
    {u"sci_medicine_alternative", C::Science, u"Alternative medicine", u"Альтернативная медицина", u"Альтэрнатыўная медыцына"},
    {u"sci_veterinary", C::Science, u"Veterinary science", u"Ветеринария", u"Ветэрынарыя"},
    {u"sci_phys", C::Science, u"Physics", u"Физика", u"Фізіка"},
    {u"sci_math", C::Science, u"Mathematics", u"Математика", u"Матэматыка"},
    {u"sci_chem", C::Science, u"Chemistry", u"Химия", u"Хімія"},
    {u"sci_biology", C::Science, u"Biology", u"Биология", u"Біялогія"},
    {u"sci_zoo", C::Science, u"Zoology", u"Зоология", u"Заалогія"},
    {u"sci_botany", C::Science, u"Botany", u"Ботаника", u"Батаніка"},
    {u"sci_ecology", C::Science, u"Ecology", u"Экология", u"Экалогія"},
    {u"sci_geo", C::Science, u"Geology & geography", u"Геология и география", u"Геалогія і геаграфія"},
    {u"geography_book", C::Science, u"Geography", u"География", u"Геаграфія"},
    {u"sci_cosmos", C::Science, u"Astronomy & space", u"Астрономия и космос", u"Астраномія і космас"},
    {u"sci_tech", C::Science, u"Engineering", u"Технические науки", u"Тэхнічныя навукі"},
    {u"sci_build", C::Science, u"Construction", u"Строительство и сопромат", u"Будаўніцтва і супраціўленне матэрыялаў"},
    {u"sci_metal", C::Science, u"Metallurgy", u"Металлургия", u"Металургія"},
    {u"sci_radio", C::Science, u"Radio electronics", u"Радиоэлектроника", u"Радыёэлектроніка"},
    {u"sci_transport", C::Science, u"Transport & aviation", u"Транспорт и авиация", u"Транспарт і авіяцыя"},
    {u"sci_theories", C::Science, u"Alternative science", u"Альтернативные науки и научные теории", u"Альтэрнатыўныя навукі і навуковыя тэорыі"},
    {u"sci_textbook", C::Science, u"Textbooks", u"Учебники и пособия", u"Падручнікі і дапаможнікі"},
    {u"tbg_school", C::Science, u"School textbooks", u"Школьные учебники", u"Школьныя падручнікі"},
    {u"tbg_secondary", C::Science, u"Vocational school textbooks", u"Учебники для средних специальных учебных заведений", u"Падручнікі для сярэдніх спецыяльных навучальных устаноў"},
    {u"tbg_higher", C::Science, u"University textbooks", u"Учебники для вузов", u"Падручнікі для ВНУ"},
    {u"sci_abstract", C::Science, u"Abstracts", u"Рефераты", u"Рэфераты"},
    {u"sci_crib", C::Science, u"Cheat sheets", u"Шпаргалки", u"Шпаргалкі"},
    {u"foreign_edu", C::Science, u"Foreign educational", u"Зарубежная образовательная литература", u"Замежная адукацыйная літаратура"},

    // --- Computers & internet ---
    {u"computers", C::Computers, u"Computers: other", u"Компьютеры: прочее", u"Камп'ютары: іншае"},
    {u"comp_www", C::Computers, u"Internet", u"Интернет", u"Інтэрнэт"},
    {u"comp_programming", C::Computers, u"Programming", u"Программирование", u"Праграмаванне"},
    {u"comp_hard", C::Computers, u"Computer hardware", u"Компьютерное железо", u"Камп'ютарнае абсталяванне"},
    {u"comp_soft", C::Computers, u"Software", u"Программы", u"Праграмы"},
    {u"comp_db", C::Computers, u"Databases", u"Базы данных", u"Базы даных"},
    {u"comp_osnet", C::Computers, u"OS & networking", u"ОС и сети", u"АС і сеткі"},
    {u"comp_dsp", C::Computers, u"Digital signal processing", u"Цифровая обработка сигналов", u"Лічбавая апрацоўка сігналаў"},
    {u"foreign_comp", C::Computers, u"Foreign computer books", u"Зарубежная компьютерная литература", u"Замежная камп'ютарная літаратура"},

    // --- Reference ---
    {u"reference", C::Reference, u"Reference: other", u"Справочная литература: прочее", u"Даведачная літаратура: іншае"},
    {u"ref_encyc", C::Reference, u"Encyclopedias", u"Энциклопедии", u"Энцыклапедыі"},
    {u"ref_dict", C::Reference, u"Dictionaries", u"Словари", u"Слоўнікі"},
    {u"ref_ref", C::Reference, u"Handbooks", u"Справочники", u"Даведнікі"},
    {u"ref_guide", C::Reference, u"Guides & manuals", u"Руководства", u"Кіраўніцтвы"},
    {u"geo_guides", C::Reference, u"Travel guides", u"Путеводители", u"Путавадзіцелі"},
    {u"foreign_desc", C::Reference, u"Foreign reference", u"Зарубежная справочная литература", u"Замежная даведачная літаратура"},

    // --- Nonfiction ---
    {u"nonfiction", C::Nonfiction, u"Nonfiction: other", u"Документальная литература: прочее", u"Дакументальная літаратура: іншае"},
    {u"nonf_all", C::Nonfiction, u"Nonfiction", u"Документальная литература", u"Дакументальная літаратура"},
    {u"nonf_biography", C::Nonfiction, u"Biography & memoirs", u"Биографии и мемуары", u"Біяграфіі і мемуары"},
    {u"nonf_publicism", C::Nonfiction, u"Journalism & essays", u"Публицистика", u"Публіцыстыка"},
    {u"nonf_criticism", C::Nonfiction, u"Criticism", u"Критика", u"Крытыка"},
    {u"travel_notes", C::Nonfiction, u"Travel writing", u"Путевые заметки", u"Падарожныя нататкі"},
    {u"foreign_publicism", C::Nonfiction, u"Foreign journalism", u"Зарубежная публицистика", u"Замежная публіцыстыка"},

    // --- Religion & spirituality ---
    {u"religion", C::Religion, u"Religion: other", u"Религия, духовность: прочее", u"Рэлігія, духоўнасць: іншае"},
    {u"religion_rel", C::Religion, u"Religion", u"Религия", u"Рэлігія"},
    {u"religion_christianity", C::Religion, u"Christianity", u"Христианство", u"Хрысціянства"},
    {u"religion_orthodoxy", C::Religion, u"Orthodox Christianity", u"Православие", u"Праваслаўе"},
    {u"religion_catholicism", C::Religion, u"Catholicism", u"Католицизм", u"Каталіцтва"},
    {u"religion_protestantism", C::Religion, u"Protestantism", u"Протестантизм", u"Пратэстантызм"},
    {u"religion_islam", C::Religion, u"Islam", u"Ислам", u"Іслам"},
    {u"religion_judaism", C::Religion, u"Judaism", u"Иудаизм", u"Іудаізм"},
    {u"religion_budda", C::Religion, u"Buddhism", u"Буддизм", u"Будызм"},
    {u"religion_hinduism", C::Religion, u"Hinduism", u"Индуизм", u"Індуізм"},
    {u"religion_paganism", C::Religion, u"Paganism", u"Язычество", u"Паганства"},
    {u"religion_esoterics", C::Religion, u"Esoterics", u"Эзотерика", u"Эзатэрыка"},
    {u"astrology", C::Religion, u"Astrology", u"Астрология", u"Астралогія"},
    {u"religion_self", C::Religion, u"Self-improvement", u"Самосовершенствование", u"Самаўдасканаленне"},
    {u"foreign_religion", C::Religion, u"Foreign religious books", u"Зарубежная религиозная литература", u"Замежная рэлігійная літаратура"},

    // --- Humor ---
    {u"humor", C::Humor, u"Humor: other", u"Юмор: прочее", u"Гумар: іншае"},
    {u"humor_all", C::Humor, u"Humor", u"Юмор", u"Гумар"},
    {u"entert_humor", C::Humor, u"Entertaining humor", u"Развлекательный юмор", u"Забаўляльны гумар"},
    {u"humor_prose", C::Humor, u"Humorous prose", u"Юмористическая проза", u"Гумарыстычная проза"},
    {u"humor_verse", C::Humor, u"Humorous verse", u"Юмористические стихи", u"Гумарыстычныя вершы"},
    {u"humor_satire", C::Humor, u"Satire", u"Сатира", u"Сатыра"},
    {u"humor_anecdote", C::Humor, u"Jokes", u"Анекдоты", u"Анекдоты"},
    {u"foreign_humor", C::Humor, u"Foreign humor", u"Зарубежный юмор", u"Замежны гумар"},

    // --- Home & family ---
    {u"home", C::Home, u"Home & family: other", u"Дом и семья: прочее", u"Дом і сям'я: іншае"},
    {u"home_cooking", C::Home, u"Cooking", u"Кулинария", u"Кулінарыя"},
    {u"home_health", C::Home, u"Health", u"Здоровье", u"Здароўе"},
    {u"home_sport", C::Home, u"Sports", u"Спорт", u"Спорт"},
    {u"home_garden", C::Home, u"Gardening", u"Сад и огород", u"Сад і агарод"},
    {u"home_pets", C::Home, u"Pets", u"Домашние животные", u"Хатнія жывёлы"},
    {u"home_crafts", C::Home, u"Hobbies & crafts", u"Хобби и ремёсла", u"Хобі і рамёствы"},
    {u"home_diy", C::Home, u"Do it yourself", u"Сделай сам", u"Зрабі сам"},
    {u"home_entertain", C::Home, u"Entertainment", u"Развлечения", u"Забавы"},
    {u"home_collecting", C::Home, u"Collecting", u"Коллекционирование", u"Калекцыянаванне"},
    {u"home_sex", C::Home, u"Sex & relationships", u"Эротика, секс", u"Эротыка, сэкс"},
    {u"upbringing_book", C::Home, u"Parenting", u"Воспитание детей", u"Выхаванне дзяцей"},
    {u"auto_regulations", C::Home, u"Cars & traffic rules", u"Автомобили и ПДД", u"Аўтамабілі і ПДР"},
    {u"foreign_home", C::Home, u"Foreign home & family", u"Зарубежная литература о доме и семье", u"Замежная літаратура пра дом і сям'ю"},

    // --- Economics & business ---
    {u"economics", C::Business, u"Economics", u"Экономика", u"Эканоміка"},
    {u"global_economy", C::Business, u"Global economy", u"Мировая экономика", u"Сусветная эканоміка"},
    {u"economics_ref", C::Business, u"Economics reference", u"Справочники по экономике", u"Эканамічныя даведнікі"},
    {u"popular_business", C::Business, u"Popular business", u"Карьера, кадры", u"Кар'ера, кадры"},
    {u"management", C::Business, u"Management", u"Управление, подбор персонала", u"Кіраванне, падбор персаналу"},
    {u"org_behavior", C::Business, u"Corporate culture", u"Корпоративная культура", u"Карпаратыўная культура"},
    {u"marketing", C::Business, u"Marketing, PR & advertising", u"Маркетинг, PR, реклама", u"Маркетынг, PR, рэклама"},
    {u"accounting", C::Business, u"Accounting & audit", u"Бухучет и аудит", u"Бухгалтарскі ўлік і аўдыт"},
    {u"banking", C::Business, u"Banking", u"Банковское дело", u"Банкаўская справа"},
    {u"stock", C::Business, u"Securities & investing", u"Ценные бумаги, инвестиции", u"Каштоўныя паперы, інвестыцыі"},
    {u"personal_finance", C::Business, u"Personal finance", u"Личные финансы", u"Асабістыя фінансы"},
    {u"small_business", C::Business, u"Small business", u"Малый бизнес", u"Малы бізнес"},
    {u"real_estate", C::Business, u"Real estate", u"Недвижимость", u"Нерухомасць"},
    {u"trade", C::Business, u"Trade", u"Торговля", u"Гандаль"},
    {u"industries", C::Business, u"Industry publications", u"Отраслевые издания", u"Галіновыя выданні"},
    {u"job_hunting", C::Business, u"Job hunting & careers", u"Поиск работы, карьера", u"Пошук працы, кар'ера"},
    {u"paper_work", C::Business, u"Office paperwork", u"Делопроизводство", u"Справаводства"},
    {u"foreign_business", C::Business, u"Foreign business books", u"Зарубежная деловая литература", u"Замежная дзелавая літаратура"},

    // --- Military ---
    {u"military", C::Military, u"Military", u"Военное дело", u"Ваенная справа"},
    {u"military_special", C::Military, u"Military affairs", u"Военное дело: прочее", u"Ваенная справа: іншае"},
    {u"military_history", C::Military, u"Military history", u"Военная история", u"Ваенная гісторыя"},
    {u"military_weapon", C::Military, u"Weapons & military equipment", u"Военная техника и вооружение", u"Ваенная тэхніка і ўзбраенне"},
    {u"military_arts", C::Military, u"Martial arts", u"Боевые искусства", u"Баявыя мастацтвы"},
    {u"nonf_military", C::Military, u"Military nonfiction", u"Военная документалистика и аналитика", u"Ваенная дакументалістыка і аналітыка"},

    // --- Art & culture ---
    {u"design", C::Art, u"Art & design", u"Искусство и дизайн", u"Мастацтва і дызайн"},
    {u"art_criticism", C::Art, u"Art criticism", u"Искусствоведение", u"Мастацтвазнаўства"},
    {u"art_world_culture", C::Art, u"World art culture", u"Мировая художественная культура", u"Сусветная мастацкая культура"},
    {u"visual_arts", C::Art, u"Visual arts & photography", u"Изобразительное искусство, фотография", u"Выяўленчае мастацтва, фатаграфія"},
    {u"painting", C::Art, u"Painting", u"Живопись", u"Жывапіс"},
    {u"architecture_book", C::Art, u"Architecture", u"Архитектура", u"Архітэктура"},
    {u"music", C::Art, u"Music", u"Музыка", u"Музыка"},
    {u"music_dancing", C::Art, u"Music & dance", u"Музыка, танцы", u"Музыка, танцы"},
    {u"cine", C::Art, u"Cinema", u"Кино", u"Кіно"},
    {u"theatre", C::Art, u"Theatre", u"Театр", u"Тэатр"},
    {u"cinema_theatre", C::Art, u"Cinema & theatre", u"Кино и театр", u"Кіно і тэатр"},
    {u"comics", C::Art, u"Comics", u"Комиксы", u"Коміксы"},

    // --- Other ---
    {u"periodic", C::Other, u"Periodicals", u"Периодические издания", u"Перыядычныя выданні"},
    {u"other", C::Other, u"Other", u"Прочее", u"Іншае"},
    {u"unrecognised", C::Other, u"Unrecognized", u"Неотсортированное", u"Неадсартаванае"},
};

// Misspelled or duplicate codes seen in real libraries -> canonical code.
constexpr const char16_t *kAliases[][2] = {
    {u"proce", u"prose"},
    {u"psy_alassic", u"psy_classic"},
    {u"sf_cyber_punk", u"sf_cyberpunk"},
    {u"sf_cyber", u"sf_cyberpunk"},
    {u"sf_steampunk", u"sf_stimpank"},
    {u"sf_postapocalypse", u"sf_postapocalyptic"},
    {u"litrpg", u"sf_litrpg"},
    {u"city_fantasy", u"sf_fantasy_city"},
    {u"romance_sf", u"love_sf"},
    {u"romance_fantasy", u"love_fantasy"},
    {u"essays", u"essay"},
    {u"prose_su_classic", u"prose_su_classics"},
    {u"det_cozy_mystery", u"det_cozy"},
};

QString str(const char16_t *s)
{
    return QString::fromUtf16(s);
}

QString pick(const Names &names, AppLanguage language)
{
    switch (language) {
    case AppLanguage::Russian:
        return str(names.ru);
    case AppLanguage::Belarusian:
        return str(names.be);
    case AppLanguage::English:
    default:
        return str(names.en);
    }
}

// Case-insensitive, ё/е-folded form used for searching.
QString fold(const QString &text)
{
    QString result = text.toLower();
    result.replace(QChar(0x0451), QChar(0x0435)); // ё -> е
    return result;
}

// Category names in all languages plus words people type for it ("detective" is not in the
// English name "Mysteries & thrillers").
QString categorySearchWords(Category category)
{
    if (category == Category::Other) {
        return QString();
    }
    QString text;
    for (const auto &row : kCategories) {
        if (row.category == category) {
            text = str(row.names.en) + QLatin1Char('\n') + str(row.names.ru) + QLatin1Char('\n') + str(row.names.be);
        }
    }
    if (category == Category::Detective) {
        text += QStringLiteral("\ndetective detectives crime");
    } else if (category == Category::Sf) {
        text += QStringLiteral("\nscience fiction sci-fi");
    } else if (category == Category::Love) {
        text += QStringLiteral("\nlove");
    }
    return text;
}

struct Index {
    QHash<QString, int> rowByCode;   // canonical code or alias -> index into kGenres
    QStringList known;               // canonical codes in table order
    QStringList searchCodes;         // canonical codes then aliases
    QStringList searchHaystacks;     // folded "code\nen\nru\nbe" per searchCodes entry
};

const Index &index()
{
    static const Index idx = [] {
        Index result;
        const int count = int(std::size(kGenres));
        result.rowByCode.reserve(count + int(std::size(kAliases)));
        result.known.reserve(count);
        // Category names are searchable too: "детектив" also finds det_action ("Боевик"),
        // thriller, … — everything in "Детективы и триллеры".
        auto haystack = [](const QString &code, const GenreRow &row) {
            QString text = code + QLatin1Char('\n') + str(row.en) + QLatin1Char('\n') + str(row.ru)
                + QLatin1Char('\n') + str(row.be);
            text += QLatin1Char('\n') + categorySearchWords(row.category);
            return fold(text);
        };
        for (int i = 0; i < count; ++i) {
            const QString code = str(kGenres[i].code);
            result.rowByCode.insert(code, i);
            result.known.append(code);
            result.searchCodes.append(code);
            result.searchHaystacks.append(haystack(code, kGenres[i]));
        }
        for (const auto &alias : kAliases) {
            const QString aliasCode = str(alias[0]);
            const auto it = result.rowByCode.constFind(str(alias[1]));
            if (it == result.rowByCode.constEnd() || result.rowByCode.contains(aliasCode)) {
                continue;
            }
            const int row = it.value();
            result.rowByCode.insert(aliasCode, row);
            result.searchCodes.append(aliasCode);
            result.searchHaystacks.append(haystack(aliasCode, kGenres[row]));
        }
        return result;
    }();
    return idx;
}

const GenreRow *findRow(const QString &code)
{
    const Index &idx = index();
    const QString trimmed = code.trimmed();
    auto it = idx.rowByCode.constFind(trimmed);
    if (it == idx.rowByCode.constEnd()) {
        it = idx.rowByCode.constFind(trimmed.toLower());
        if (it == idx.rowByCode.constEnd()) {
            return nullptr;
        }
    }
    return &kGenres[it.value()];
}

const Names &categoryNames(Category category)
{
    for (const auto &row : kCategories) {
        if (row.category == category) {
            return row.names;
        }
    }
    return kCategories[std::size(kCategories) - 1].names;
}

} // namespace

namespace GenreCatalog {

QString displayName(const QString &code, AppLanguage language)
{
    const GenreRow *row = findRow(code);
    if (!row) {
        return code;
    }
    return pick(Names{row->en, row->ru, row->be}, language);
}

QString displayList(const QString &codesJoined, AppLanguage language)
{
    const QStringList parts = codesJoined.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList names;
    names.reserve(parts.size());
    for (const QString &part : parts) {
        const QString code = part.trimmed();
        if (!code.isEmpty()) {
            names.append(displayName(code, language));
        }
    }
    return names.join(QStringLiteral(", "));
}

QStringList codesMatching(const QString &text)
{
    const QString needle = fold(text.trimmed());
    if (needle.isEmpty()) {
        return {};
    }
    const Index &idx = index();
    QStringList result;
    for (int i = 0; i < idx.searchCodes.size(); ++i) {
        if (idx.searchHaystacks.at(i).contains(needle)) {
            result.append(idx.searchCodes.at(i));
        }
    }
    return result;
}

QStringList knownCodes()
{
    return index().known;
}

QString categoryName(const QString &code, AppLanguage language)
{
    const GenreRow *row = findRow(code);
    return pick(categoryNames(row ? row->category : Category::Other), language);
}

QString categoryKey(const QString &code)
{
    return categoryName(code, AppLanguage::English);
}

QStringList categoryKeys()
{
    QStringList keys;
    for (const auto &row : kCategories) {
        keys << str(row.names.en);
    }
    return keys;
}

QString categoryNameForKey(const QString &key, AppLanguage language)
{
    for (const auto &row : kCategories) {
        if (str(row.names.en) == key) {
            return pick(row.names, language);
        }
    }
    return key;
}

QString searchText(const QString &code)
{
    const Index &idx = index();
    const qsizetype i = idx.searchCodes.indexOf(code.trimmed());
    return i >= 0 ? idx.searchHaystacks.at(i) : fold(code);
}

QString categorySearchText(const QString &key)
{
    for (const auto &row : kCategories) {
        if (str(row.names.en) == key) {
            return fold(categorySearchWords(row.category));
        }
    }
    return fold(key);
}

} // namespace GenreCatalog
