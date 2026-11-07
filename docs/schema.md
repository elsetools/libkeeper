# fb2lib SQLite schema — contract (schemaVersion 3)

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
    archive_path          TEXT NOT NULL, -- absolute path of the .zip or plain .fb2 on disk
    entry_path            TEXT,     -- '' for a plain .fb2; otherwise zip member path,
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
    dup_key               TEXT,     -- title_lc || U+001F || author_lc
    duplicate_of          INTEGER,  -- NULL = this is the preferred copy (or unique);
                                    -- otherwise id of the preferred copy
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
```

Indexes (names are stable). Layout version is stored in `settings.browseIndexLayout` (currently 2):
every sort index ends with `id` and the year columns, so year filters are evaluated inside
the index while it is scanned in sort order.

| index | columns | used for |
|---|---|---|
| `idx_books_author` | `author_lc, title_lc, id, year_of_publication, year_added_to_library` | sort by author |
| `idx_books_title` | `title_lc, author_lc, id, year_of_publication, year_added_to_library` | sort by title |
| `idx_books_genre` | `genre_lc, author_lc, title_lc, id, year_of_publication, year_added_to_library` | sort by genre |
| `idx_books_language` | `language_lc, author_lc, title_lc, id, year_of_publication, year_added_to_library` | sort/filter by language |
| `idx_books_series` | `series_lc, series_number` | series listing |
| `idx_books_year_publication` | `year_of_publication, author_lc, title_lc, id, year_added_to_library` | sort/filter by year |
| `idx_books_year_added` | `year_added_to_library, author_lc, title_lc, id, year_of_publication` | sort/filter by added |
| `idx_books_dup_key` | `dup_key` | duplicate detection |
| `idx_books_duplicate_of` | `duplicate_of` | "hide duplicates" filter |
| `idx_book_authors_author` | `book_authors(author_id)` | books by author |
| `idx_book_genres_genre` | `book_genres(genre)` | books by genre |
| `idx_authors_name_lc` | `authors(name_lc)` | author prefix search |

Triggers keep `books_fts`, `book_authors` and `book_genres` consistent when rows of `books`
are deleted or updated (`books_ai`, `books_ad`, `books_au`). Readers never need to touch them.

## settings keys

| key | meaning |
|---|---|
| `schemaVersion` | `3` |
| `absoluteLibraryPath` | library root folder; every `archive_path` must be inside it |
| `collectionName` | display name |
| `exportPathTemplate` | desktop export template |
| `lastScan` | ISO-8601 time of the last finished scan/update |
| `ftsValid` | `1` when `books_fts` is in sync; readers fall back to `LIKE` on `*_lc` columns otherwise |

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

## Ordering (same in desktop and web)

Every sort ends with `id` in the same direction, so pagination is stable.

| sort | ORDER BY |
|---|---|
| title | `title_lc, author_lc, id` |
| author (default) | `author_lc, title_lc, id` |
| genre | `genre_lc, author_lc, title_lc, id` |
| year | `year_of_publication, author_lc, title_lc, id` |
| added | `year_added_to_library, author_lc, title_lc, id` |
| language | `language_lc, author_lc, title_lc, id` |
| location | `archive_path, entry_path, id` |

## Reading a book

1. Check that `archive_path` is inside `settings.absoluteLibraryPath` (after canonicalization).
2. `entry_path == ''` → the file at `archive_path` is the `.fb2`.
3. Otherwise split `entry_path` on U+001F. Open `archive_path` as a zip and read member
   `segments[0]`. For every further segment, open the bytes just read as a zip (in memory) and
   read member `segments[i]`. The last result is the `.fb2`.

## Headless CLI (desktop binary)

```
fb2lib --update <db.sqlite> [--threads N] [--retry-failed] [--remove-missing]
fb2lib --rebuild <db.sqlite> <library-folder> [--threads N]
fb2lib --import-inpx <db.sqlite> <file.inpx> <library-folder>
fb2lib --verify-inpx <db.sqlite> <file.inpx>
fb2lib --vacuum <db.sqlite>
```

Output is line-based on stdout: `PROGRESS <processed> <total>` during the scan, then
`DONE books=<n> files=<n> removed=<n> warnings=<n>`. Warnings go to stderr as `WARNING <text>`.
The exit code is 0 on success and non-zero on error.
