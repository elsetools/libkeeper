# LibKeeper SQLite schema — contract (schemaVersion 5)

The desktop app (C++/Qt) is the only **writer**. Other programs (the Rust web server in
`web/`) must open the database **read-only** and must refuse to run if
`settings.schemaVersion` is not a version they know.

The database runs in WAL mode (`PRAGMA journal_mode=WAL`), so readers never block the writer.

## Tables

```sql
CREATE TABLE books (
    id                    INTEGER PRIMARY KEY AUTOINCREMENT,
    title                 TEXT NOT NULL,
    author                TEXT,     -- display string: authors joined with ", "
    genre                 TEXT,     -- FB2 genre codes joined with ", " (e.g. "sf, sf_humor")
    series                TEXT,
    series_number         INTEGER,  -- <sequence number="..">, 0/NULL = none
    year_of_publication   INTEGER,  -- 0/NULL = unknown
    year_added_to_library INTEGER,  -- year the book first appeared in this DB
    language              TEXT,
    archive_path          TEXT NOT NULL, -- path of the .zip / plain book file (.fb2, .epub, .pdf, ...),
                                    -- RELATIVE to settings.absoluteLibraryPath, '/' separators (v4; v3 was absolute)
    entry_path            TEXT,     -- '' for a plain file; otherwise zip member path,
                                    -- nested zips separated by U+001F, e.g. "1006.zip\x1f1006.fb2"
    title_lc              TEXT,     -- searchKey(title)
    author_lc             TEXT,     -- searchKey(author)
    genre_lc              TEXT,     -- searchKey(genre)
    language_lc           TEXT,     -- searchKey(language)
    series_lc             TEXT,     -- searchKey(series)
    annotation            TEXT,     -- plain text, max 4000 chars
    book_size             INTEGER,  -- uncompressed .fb2 size in bytes
    doc_id                TEXT,     -- <document-info><id>
    lib_id                TEXT,     -- Librusec id (INPX LIBID / numeric file name), may be NULL
    lib_date              TEXT,     -- 'YYYY-MM-DD' date the book was added to Librusec (INPX), may be NULL
    keywords              TEXT,
    duplicate_of          INTEGER,  -- duplicates = same (title_lc, author_lc). NULL = preferred copy (or unique);
                                    -- otherwise id of the preferred copy
    -- v4
    format                TEXT NOT NULL DEFAULT 'fb2', -- see "Formats" (v4: 'fb2' | 'epub'; v5 adds more)
    book_key              TEXT NOT NULL, -- stable identity across rescans, see "Book identity"
    added_date            TEXT,     -- 'YYYY-MM-DD' the book appeared in the library: lib_date when
                                    -- known (INPX), else the date this DB first saw it
    lib_rate              INTEGER,  -- Librusec rating 1..5 from INPX LIBRATE, 0/NULL = none
    -- v5
    format_of             INTEGER,  -- NULL = a book of its own. Otherwise this row is another FORMAT of
                                    -- the book with id = format_of (e.g. the .pdf next to the .epub);
                                    -- such rows are hidden everywhere, see "Multi-format books"
    formats               TEXT,     -- on the primary row of a multi-format book: comma-separated formats
                                    -- of all its files INCLUDING its own, in preference order, e.g.
                                    -- 'epub,pdf'. NULL for single-file books (and for format_of rows)
    page_count            INTEGER,  -- number of pages (pdf, djvu), NULL = unknown
    UNIQUE(archive_path, entry_path)
);

CREATE TABLE authors (
    id      INTEGER PRIMARY KEY,
    name    TEXT NOT NULL UNIQUE,   -- "First Middle Last" as in the FB2
    name_lc TEXT NOT NULL           -- searchKey(name)
);
CREATE TABLE book_authors (
    book_id   INTEGER NOT NULL,
    author_id INTEGER NOT NULL,
    position  INTEGER NOT NULL,     -- 0-based order of the author in the book
    PRIMARY KEY (book_id, author_id)
);
CREATE TABLE book_genres (
    book_id INTEGER NOT NULL,
    genre   TEXT NOT NULL,          -- single FB2 genre code
    PRIMARY KEY (book_id, genre)
);

-- Full-text index over the folded columns (trigram => substring search, >= 3 chars).
CREATE VIRTUAL TABLE books_fts USING fts5(
    title_lc, author_lc, series_lc,
    content='books', content_rowid='id', tokenize='trigram'
);

CREATE TABLE scanned_archives (
    path_to_archive TEXT PRIMARY KEY,   -- path RELATIVE to settings.absoluteLibraryPath
    fully_scanned   INTEGER NOT NULL DEFAULT 0,
    books_count     INTEGER NOT NULL DEFAULT 0,
    file_size       INTEGER NOT NULL DEFAULT -1,
    modified_time   INTEGER NOT NULL DEFAULT -1  -- seconds since epoch
);

CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT);

-- ---- user data (v4). Keyed by book_key so it survives rescans, full rebuilds and moves. ----
CREATE TABLE user_books (
    book_key   TEXT PRIMARY KEY,
    rating     INTEGER NOT NULL DEFAULT 0,  -- 0 = none, 1..5
    read       INTEGER NOT NULL DEFAULT 0,  -- 1 = read
    read_date  TEXT,                        -- 'YYYY-MM-DD' when marked read
    review     TEXT,                        -- free text
    updated_at TEXT NOT NULL                -- ISO-8601
);
CREATE TABLE user_groups (
    id      INTEGER PRIMARY KEY,
    name    TEXT NOT NULL UNIQUE,
    builtin INTEGER NOT NULL DEFAULT 0      -- id 1 "Favorites" is builtin (cannot be deleted)
);
CREATE TABLE user_group_books (
    group_id INTEGER NOT NULL,
    book_key TEXT NOT NULL,
    added_at TEXT NOT NULL,
    PRIMARY KEY (group_id, book_key)
);
-- Metadata corrections made in the desktop app. NULL column = field not edited.
-- They are re-applied whenever the book is (re)scanned.
CREATE TABLE user_edits (
    book_key      TEXT PRIMARY KEY,
    title         TEXT,
    authors       TEXT,     -- U+001F separated
    genres        TEXT,     -- U+001F separated codes
    series        TEXT,
    series_number INTEGER,
    language      TEXT,
    year          INTEGER,
    updated_at    TEXT NOT NULL
);
-- Author rename / merge and series rename. from_lc = searchKey(old name).
CREATE TABLE author_aliases (from_lc TEXT PRIMARY KEY, to_name TEXT NOT NULL);
CREATE TABLE series_aliases (from_lc TEXT PRIMARY KEY, to_name TEXT NOT NULL);
-- v5: the user's manual "combine formats" / "separate formats" decisions (desktop only; other
-- readers ignore it). Books whose book_key maps to the same group_key are formats of one book.
CREATE TABLE format_links (book_key TEXT PRIMARY KEY, group_key TEXT NOT NULL);
```

### Book identity (`book_key`)

```
book_key = 'lib:' || lib_id                                   -- when lib_id is not NULL/''
         | 'file:' || archive_path || U+001F || entry_path    -- otherwise
```

User data tables reference `book_key`; a key may currently match no book (file removed) —
readers must treat such rows as orphans, not errors.

Indexes (names are stable). Layout version is stored in `settings.browseIndexLayout` (currently 5).
Layout 5 is "Libruks-style": no sort indexes — search goes through `books_fts`, sorting the whole
library is a full sort (~0.6 s for 471k rows; 50-row pages ≈ 120 ms), filtered results are small.

| index | columns | used for |
|---|---|---|
| `idx_books_series` | `series_lc, series_number` | series listing |
| `idx_books_year_added` | `year_added_to_library, author_lc, title_lc, id, year_of_publication` | sort/filter by added |
| `idx_books_book_key` | `book_key` | user data joins |
| `idx_books_duplicate_of` | `duplicate_of` | "hide duplicates" filter |
| `idx_books_format_of` | `format_of` **WHERE format_of IS NOT NULL** (partial, v5) | hiding / finding format_of rows |
| `idx_book_authors_author` | `book_authors(author_id)` | books by author |
| `idx_book_genres_genre` | `book_genres(genre)` | books by genre |
| `idx_authors_name_lc` | `authors(name_lc)` | author prefix search |

Triggers keep `books_fts`, `book_authors` and `book_genres` consistent when rows of `books`
are deleted or updated (`books_ai`, `books_ad`, `books_au`). Readers never need to touch them.

## settings keys

| key | meaning |
|---|---|
| `schemaVersion` | `5` (the desktop app migrates 3 → 4 → 5 in place when it opens a database; `libkeeper-web` accepts only `5`) |
| `absoluteLibraryPath` | library root folder; `archive_path` is relative to it. Moving the library = changing this value |
| `inpxPath` | INPX catalog used for enrichment (relative to the library root or absolute), optional |
| `inpxSignature` | `<size>:<mtime>` of the INPX last applied |
| `collectionName` | display name |
| `exportPathTemplate` | desktop export template |
| `lastScan` | ISO-8601 time of the last finished scan/update |
| `ftsValid` | `1` when `books_fts` is in sync; readers fall back to `LIKE` on `*_lc` columns otherwise |

## Formats (v5)

`books.format` is one of the values below. `fb2` and `epub` may live inside zip archives
(`entry_path` set); every other format is always a plain file (`entry_path = ''`,
`archive_path` = the file, relative to `absoluteLibraryPath`). Such files can be hundreds of MB:
readers must stream them, never load them into memory, and must not try to read covers from them.

| format | extension | MIME type (download) |
|---|---|---|
| `fb2` | `.fb2` | `application/x-fictionbook+xml` (OPDS: `application/fb2+xml`; `.fb2.zip`: `application/fb2+zip`) |
| `epub` | `.epub` | `application/epub+zip` |
| `pdf` | `.pdf` | `application/pdf` |
| `djvu` | `.djvu` | `image/vnd.djvu` |
| `mobi` | `.mobi` | `application/x-mobipocket-ebook` |
| `azw3` | `.azw3` | `application/vnd.amazon.ebook` |
| `rtf` | `.rtf` | `application/rtf` |
| `doc` | `.doc` | `application/msword` |
| `docx` | `.docx` | `application/vnd.openxmlformats-officedocument.wordprocessingml.document` |
| `chm` | `.chm` | `application/vnd.ms-htmlhelp` |

### Multi-format books (v5)

Files of one book in different formats (e.g. `Name.epub` and `Name.pdf` in one folder, or files
the user combined manually, see `format_links`) form one **book**:

- The **primary row** (`format_of IS NULL`) is the book. Its `formats` lists every format of the
  book in preference order (its own first), e.g. `'epub,pdf'`; `NULL` for single-file books.
- Every other file has its own row with `format_of = <primary id>` (its own `archive_path`,
  `format`, `book_size`, `page_count`, ...).

**Hiding rule.** Rows with `format_of IS NOT NULL` are never shown as separate books: they are
excluded from lists, search results, counts, facets (genre / language / author / series counts),
groups, OPDS feeds, "new arrivals" and statistics. The set is small (empty for an INPX library)
and readable from the partial index (`SELECT id FROM books WHERE format_of IS NOT NULL`), so
readers should not slow down the big sorted scans for it. Measured on 471k books (author-sorted
page, full sort ≈ 60 ms): `b.format_of IS NULL` costs ≈ +10 ms, `b.id NOT IN (SELECT id ...)`
≈ +35 ms. What the desktop app and `libkeeper-web` do instead:

- set empty → no condition at all;
- small set → load the ids, fetch `LIMIT n + <set size>` rows and skip those ids while reading;
  counts = `count(filter) - count(filter AND id IN set)` (the second one walks the set);
  facet counts (genres, languages) likewise subtract the set's counts;
- large set (web: > 1000 rows) → `b.format_of IS NULL` in the query.

The files of a book (for "download as PDF" etc.) are `WHERE id = :primary OR format_of = :primary`.

**Format filter.** Filtering by format `X` matches the primary rows that have a file in `X`:

```sql
(format = 'X' OR ',' || formats || ',' LIKE '%,X,%')
```

**Duplicates** (`duplicate_of`) are computed over primary rows only (`format_of` rows never are,
nor point to, duplicates).

## searchKey (case/letter folding) — MUST be identical in every implementation

```
searchKey(s) = lowercase(s) with every 'ё' (U+0451) replaced by 'е' (U+0435)
```

`lowercase` is the Unicode default lower-case mapping (Qt `QString::toLower()`,
Rust `str::to_lowercase()`). Queries apply the same function to user input and match
with `LIKE '%' || key || '%' ESCAPE '\'` (escape `\`, `%`, `_`), or with the FTS table when the
needle is at least 3 characters:

```sql
id IN (SELECT rowid FROM books_fts WHERE title_lc LIKE ?)   -- trigram index accelerates LIKE
```

Test vectors shared by C++ and Rust tests: [`search_key_vectors.json`](search_key_vectors.json).

### "Search everything" (`q`)

Split `searchKey(q)` on whitespace into words. A book matches when **every** word is a substring of
`title_lc`, `author_lc` or `series_lc` (any column, words may hit different columns):

```sql
-- all words with >= 3 characters, as one FTS5 query: "w1" AND "w2" (each word double-quoted,
-- inner '"' doubled); the trigram tokenizer makes each phrase a substring match in any column
id IN (SELECT rowid FROM books_fts WHERE books_fts MATCH ?)
-- each shorter word (or every word when ftsValid != 1):
(title_lc LIKE ? ESCAPE '\' OR author_lc LIKE ? ESCAPE '\' OR series_lc LIKE ? ESCAPE '\')
```

Example: `пуш евг` finds «Евгений Онегин» by Пушкин.

## Ordering (same in desktop and web)

Every sort ends with `id` in the same direction, so pagination is stable.

| sort | ORDER BY |
|---|---|
| title | `title_lc, author_lc, id` |
| author (default) | `author_lc, title_lc, id` |
| genre | `genre_lc, author_lc, title_lc, id` |
| year | `year_of_publication, author_lc, title_lc, id` |
| added | `added_date, author_lc, title_lc, id` |
| language | `language_lc, author_lc, title_lc, id` |
| location | `archive_path, entry_path, id` |

## Reading a book

1. Join `settings.absoluteLibraryPath` and `archive_path`; the canonical result must stay inside
   the library root.
2. `entry_path == ''` → that file is the book (any format, see `format`).
3. Otherwise split `entry_path` on U+001F. Open `archive_path` as a zip and read member
   `segments[0]`. For every further segment, open the bytes just read as a zip (in memory) and
   read member `segments[i]`. The last result is the book file.

### Cover

- `fb2`: `<description><title-info><coverpage><image l:href="#ID"/>` (any namespace prefix for
  `href`) → the `<binary id="ID" content-type="image/...">` element; its text is base64.
- `epub`: `META-INF/container.xml` → OPF; cover item = manifest item with
  `properties~="cover-image"`, else the item whose id is `<meta name="cover" content="ID"/>`.
- other formats: no cover (readers must not open the file for it). A multi-format book may use
  the cover of its `fb2` / `epub` file.

### Links

- Librusec page: `http://lib.rus.ec/b/<lib_id>` (only when `lib_id` is set).

## Headless CLI (desktop binary)

```
libkeeper --update <db.sqlite> [--threads N] [--retry-failed] [--remove-missing]
libkeeper --rebuild <db.sqlite> <library-folder> [--threads N]
libkeeper --import-inpx <db.sqlite> <file.inpx> <library-folder>
libkeeper --verify-inpx <db.sqlite> <file.inpx>
libkeeper --vacuum <db.sqlite>
libkeeper --sync-inpx <db.sqlite> [--force]
```

Output is line-based on stdout: `PROGRESS <processed> <total>` during the scan, then
`DONE books=<n> files=<n> removed=<n> warnings=<n>`, then `CATALOG updated=<n> <inpx>` /
`CATALOG unchanged <inpx>` / `CATALOG none` (INPX auto-sync). Warnings go to stderr as `WARNING <text>`.
The exit code is 0 on success and non-zero on error.
