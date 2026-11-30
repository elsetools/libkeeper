# libkeeper-web — read-only web interface and OPDS catalog

`web/` is a Rust (axum + tokio + rusqlite) server that browses an libkeeper database and serves
books from the library folder. The desktop app stays the only writer; the server opens the
database read-only (`file:...?mode=ro`, `SQLITE_OPEN_READ_ONLY`, `PRAGMA query_only=1`) and
follows the contract in [`schema.md`](schema.md). It refuses to start unless
`settings.schemaVersion` is `5`. Version 3/4 databases are refused with a message to open them
once in the desktop app, which upgrades them in place.

## Build and run

```sh
cd web
cargo build --release
./target/release/libkeeper-web --db ~/libkeeper.sqlite                # http://127.0.0.1:8080
./target/release/libkeeper-web --config deploy/libkeeper-web.example.toml
```

| option | env | TOML | default |
| --- | --- | --- | --- |
| `--db PATH` (repeatable) | `LIBKEEPER_DB` | `db` | required (or `[[collections]]`) |
| `--bind IP:PORT` | `LIBKEEPER_BIND` | `bind` | `127.0.0.1:8080` |
| `--password PW` | `LIBKEEPER_PASSWORD` | `password` | none |
| `--password-file F` | `LIBKEEPER_PASSWORD_FILE` | `password_file` | none |
| `--library-root DIR` | `LIBKEEPER_LIBRARY_ROOT` | `library_root` | `settings.absoluteLibraryPath` |
| `--libkeeper-bin PATH` | `LIBKEEPER_BIN` | `libkeeper_bin` | none (update disabled) |
| `--converter PATH` | `LIBKEEPER_CONVERTER` | `converter` | `libkeeper_bin` (none: no conversions, no Send to Kindle) |
| | `LIBKEEPER_SMTP_PASSWORD` | `[kindle]` | none (see "Converting and Send to Kindle") |
| `--immutable` | `LIBKEEPER_IMMUTABLE` | `immutable` | false |
| `--pool-size N` | `LIBKEEPER_POOL_SIZE` | `pool_size` | 8 |
| `--trusted-proxy IP[/N],…` | `LIBKEEPER_TRUSTED_PROXIES` | `trusted_proxies = [...]` | none |
| `--config FILE` | `LIBKEEPER_CONFIG` | | none |

CLI/env values override the TOML file. Logging: `RUST_LOG=debug`.

Behind a reverse proxy (Caddy, nginx) list the proxy's address in `trusted_proxies`: the
failed-login limit (10 per minute per address) then counts each visitor from `X-Forwarded-For`
instead of locking everyone out together. The header is believed only from those addresses; the
rightmost hop that is not a trusted proxy is the client. Failed logins are logged with the address.

### Several collections

One server can serve several collections (databases). List them in the config file:

```toml
[[collections]]
db = "/data/librusec.sqlite"
id = "librusec"              # optional: URL name (/c/librusec); default from the name or file name
name = "Librusec"            # optional: default collectionName from the database, else the file name
library_root = "/library/librusec"   # optional, as library_root above
# immutable = true           # optional, default = top-level immutable

[[collections]]
db = "/data/mybooks.sqlite"
library_root = "/library/books"
```

or repeat `--db` (each library folder then comes from its database). `[[collections]]` in the file
wins over `--db` / `LIBKEEPER_DB` / `library_root` (so the Docker image's defaults do not get in the way).

* Each collection lives under `/c/<id>/…`: web pages, `/api/…`, `/opds/…`, `/health`. Pages show
  a switcher between collections; all links stay inside the current collection.
* The first collection also answers at the unprefixed URLs (old bookmarks, OPDS readers set up
  earlier); there `/opds` is a navigation feed of the collections.
* With a single collection nothing changes: no `/c/` prefix, `/opds` is the catalog root.
* One password and one session for all collections. The update action runs per collection.
* OPDS entry ids include the collection id (`urn:libkeeper:<id>:book:<n>`): book ids repeat across
  databases.

* Binding to anything other than a loopback address **requires a password**; the server
  refuses to start otherwise.
* `archive_path` is relative to `settings.absoluteLibraryPath` (schema v4). `library_root`
  replaces that folder (for containers or a NAS that mounts the library elsewhere): files are
  looked up as `library_root/archive_path`.
* WAL and read-only media: a read-only SQLite connection to a WAL database needs the `-shm`
  file to exist or be creatable. Either give the server write access to the **folder** of the
  DB (it still never writes the DB), or set `immutable` when the DB lives on read-only media and
  does not change while the server runs (the server then does not see desktop updates until it
  restarts).

## Endpoints

| path | description |
| --- | --- |
| `GET /health` | `{"status":"ok","books":N,"schemaVersion":5}` (no auth) |
| `GET /api/books` | filtered, sorted, keyset-paginated list (see below) |
| `GET /api/books/{id}` | details: annotation, authors (ids), genre codes, location, `format`, `added_date`, `lib_rate`, `librusec_url`, `book_key`, `user` (rating/read/read_date/review or `null`), `groups`, `cover_url`, `formats`, `page_count`, `files` (`[{id, format, size, page_count?, download_url}]`, main file first; `format_of` on another format's row) |
| `GET /api/books/{id}/download[?format=…]` | the book file, byte-identical to the archive member, with the MIME type of its format (fb2, epub, pdf, djvu, mobi, azw3, rtf, doc, docx, chm — see `schema.md`); plain files are streamed. `format=<fmt>` serves that file of a multi-format book (`400` if it has none); `format=zip` builds an `.fb2.zip` on the fly from the FB2 file |
| `GET /api/books/{id}/convert/{epub,kepub,azw3,mobi,kindle}` | the book converted from its EPUB (else FB2) file by the desktop converter, with the library metadata; `.kepub.epub` for KEPUB; `kindle` is the EPUB Send to Kindle gets (`--for-kindle`), for Amazon's upload page. `400` when the book has neither file, `422` when the converter rejects it, `404` without `converter` |
| `POST /api/books/{id}/kindle` | form `to=<n>` (index into `[kindle] to`, default 0) → `{"sent_to": "…"}`; `404` without `[kindle]`, `422` for formats Amazon does not take, `502` when sending fails |
| `GET /books/{id}/cover`, `/api/books/{id}/cover` | cover image (JPEG/PNG/GIF/WebP only), `404` when the book has none. `Cache-Control: private, max-age=86400`, `ETag` (`"cover-<id>-<book_size>-<format>"`), `If-None-Match` → `304` without reading the file |
| `GET /api/groups` | user groups `[{id, name, builtin, books}]` (books of the library in the group; orphaned keys not counted) |
| `POST /api/download` | form `ids=1&ids=2…` (max 100) → one zip; unreadable books are listed in `errors.txt` |
| `GET /api/genres`, `/api/languages` | facet counts (`book_genres`, `language_lc`); cached until `lastScan` changes (max 10 min) |
| `GET /api/authors?prefix=&limit=` | authors by `name_lc` prefix, with book counts |
| `GET /api/series?prefix=&limit=` | series by prefix, with book counts |
| `GET /api/update`, `POST /api/update` | update status / start `libkeeper --update` (see W10) |
| `GET /opds` … | OPDS 1.2 catalog (below) |
| `GET /`, `/rows`, `/book/{id}`, `POST /book/{id}/kindle`, `/groups`, `/login`, `/update`, `/lang/{en,ru,be}` | HTML UI |

### `/api/books` parameters

| param | meaning |
| --- | --- |
| `q` | "search everything" (schema.md): `searchKey(q)` split on whitespace; **every** word must be a substring of title, author or series (words may hit different columns) |
| `title`, `author`, `series`, `genre`, `language` | substring of the folded column (`*_lc`) |
| `genre_code` | exact FB2 genre code via `book_genres` |
| `lang` | exact `language_lc` |
| `format` | `fb2`, `epub`, `pdf`, … — matches any file of a multi-format book |
| `author_id` | books of one author via `book_authors` |
| `series_exact` | exact series (`series_lc = searchKey(x)`) |
| `year_from`, `year_to` | `year_of_publication` range; unknown years (0/NULL) never match a range |
| `added_from`, `added_to` | year range on `added_date`: `added_date >= 'YYYY-01-01'` / `<= 'YYYY-12-31'`; NULL never matches |
| `hide_dups=1` | `duplicate_of IS NULL` |
| `read=1` / `read=0` | marked read / not marked read in the desktop app (`user_books.read`) |
| `rating_min=N` | user rating ≥ N (`user_books.rating`, 1–5) |
| `group=ID` | books in user group `ID` (`user_group_books`; `1` = Favorites) |
| `read=opened` | opened from the desktop app (`user_books.opened_at` set; nothing matches in databases without that column) |
| `annotation`, `keywords` | contains, Unicode-folded: `fold(col) LIKE '%searchKey(x)%'` (`fold` = searchKey, registered on every connection as in the desktop app). No index: scans every book (≈ 0.2 s on 471k) |
| `added_days=N` | added in the last N days: `added_date >= date('now', '-N days')` |
| `lib_rate_min=N` | Librusec rating ≥ N (`lib_rate`) |
| `folder=a/b` | books under that folder of the library (and its sub-folders): `archive_path >= 'a/b/' AND archive_path < 'a/b0'`; leading/trailing `/` ignored, `..` ignored |
| `genre` | substring of the genre codes, **or** any code whose name (en/ru/be) contains it — "детектив" finds `detective`, `det_classic`, … |
| `fulltext` | words in the books' text from the desktop's full-text index `<db>.fulltext.sqlite` (desktop syntax: words match as prefixes, `"phrase"`, `-word`, `OR`). Nothing matches when the collection has no index |
| `also_in=1` / `also_in=2` | (several collections) also in another collection / only in this one, matched like the desktop: same normalized title and author key, any file, format or edition; a 12+ character title also matches when one side has no author. Built on first use (≈ 1.5 s for 473k books), cached until a database file changes |
| `sort` | `title`, `author` (default), `genre`, `year`, `added` (`added_date, author_lc, title_lc, id`), `language`, `location`; also `id`, `series` (`series_number, title_lc, id`) and `new` (`added_date, id`) for OPDS |
| `order` | `asc` (default) / `desc`; applies to every column, including the final `id` |
| `limit` | 1–200, default 50 |
| `after` | opaque cursor from the previous response's `next` |
| `total=1` | also return `total` (COUNT of matches) |

Response: `{"books":[…], "next": "<cursor>"|null, "total": N?}`.

Text needles are folded with `searchKey()`. A needle of 3+ characters without `%`, `_` or `\`
uses `books_fts` (`id IN (SELECT rowid FROM books_fts WHERE col LIKE ?)`) when
`settings.ftsValid` = `1`; otherwise `col LIKE '%…%' ESCAPE '\'` on the `*_lc` column. Both
paths give the same results (tested).

`q` follows schema.md exactly: all words of 3+ characters go into one FTS5 query
`books_fts MATCH '"w1" AND "w2"'` (inner `"` doubled); each shorter word (every word when
`ftsValid` ≠ `1`) adds `(title_lc LIKE ? OR author_lc LIKE ? OR series_lc LIKE ?)`.

User-data filters are `book_key IN (SELECT book_key FROM user_books|user_group_books WHERE …)`
(`read=0`: `NOT IN … read = 1`), using `idx_books_book_key` and the user tables' primary keys.

Query plan: with FTS/genre conditions the server first tries the index-ordered scan with row
predicates (`LIKE` on `*_lc`, per-row `book_genres` probe) under a 15 ms budget (SQLite
progress handler). That is fastest when many rows match. If the budget runs out (few
matches), it re-runs with the set form (`id IN (SELECT rowid FROM books_fts …)`). Both plans
return identical pages (tested). The UI loads the total count lazily (`/count`).

Measured on a synthetic 471k-book DB (`tests/perf.rs`, release build, 100 rows/page): plain
sorts and keyset pages 0–1 ms; dense or sparse FTS needles 0–19 ms; a 3-column `q` with a
mid-frequency needle about 34 ms. Worst case is about 90 ms: a filter that matches many
rows (78k) but none at the start of the sort order. The scan budget runs out and the set
plan has to materialize every match. `/api/genres` takes about 70 ms uncached.

Keyset pagination: the cursor stores the sort-column values and `id` of the last row.
The next-page condition is generated to match SQLite's `ORDER BY` exactly, including NULL
sort keys (NULLs first in ASC, last in DESC). For ascending sorts a leading `col >= ?` lets
SQLite seek in the index.

## OPDS 1.2

| path | feed |
| --- | --- |
| `/opds` | navigation root (with several collections, the unprefixed `/opds` lists the collections) |
| `/opds/opensearch.xml` | OpenSearch description (absolute URL from `Host` / `X-Forwarded-Proto`) |
| `/opds/search?q=` | acquisition: title/author/series search |
| `/opds/new` | acquisition: new arrivals, `added_date DESC, id DESC` |
| `/opds/authors[?prefix=]` | navigation: prefix drill-down (≤100 entries per level), then authors |
| `/opds/author/{id}` | acquisition: books of the author |
| `/opds/genres`, `/opds/genre/{code}` | genre list with counts / books of a genre |
| `/opds/series[?prefix=]`, `/opds/series/books?name=` | series drill-down / books by `series_number` |
| `/opds/groups`, `/opds/group/{id}` | navigation: user groups with counts / acquisition: books of a group (by title, duplicates shown) |

Acquisition feeds hide duplicates (except group feeds), have 50 entries and a `rel="next"`
link. FB2 entries have `fb2` (`application/fb2+xml`) and `fb2.zip` (`application/fb2+zip`)
open-access links; EPUB entries have one `application/epub+zip` link. Every entry links
`http://opds-spec.org/image` and `…/image/thumbnail` to `/books/{id}/cover` (the cover is
extracted on request, so books without one answer `404`), plus authors with links to their
feeds, `dc:language`, `dc:issued`, genre categories, the annotation, and `updated` from
`added_date`. With `converter` set, entries with an EPUB or FB2 file also get links for the
formats the book does not have: `application/epub+zip`, `application/kepub+zip` (Kobo),
`application/vnd.amazon.ebook` (AZW3) and `application/x-mobipocket-ebook` (MOBI), each with a
`title`, after the book's own files. Search (`/opds/search`, OpenSearch) uses the `q` semantics above.
With a password set, OPDS readers use HTTP Basic auth (any user name).

## Security

* Optional single password: HTTP Basic (OPDS/API clients) or `/login` form → `HttpOnly`,
  `SameSite=Strict` session cookie (sessions are in memory; a restart logs everyone out).
* 10 failed attempts per minute per client IP → `429` for that IP, also for correct passwords.
* Headers: CSP (`default-src 'self'`, no inline scripts), `X-Content-Type-Options: nosniff`,
  `X-Frame-Options: DENY`, `Referrer-Policy: same-origin`. Cross-site `POST`s (by
  `Sec-Fetch-Site`/`Origin`) are rejected.
* Downloads and covers: `archive_path` is joined to the library root; it must contain no `..`,
  and the canonical result must be inside the canonical root (symlinks out of the library are
  rejected). An absolute `archive_path` is accepted only when it lies inside
  `absoluteLibraryPath`. Archive members (book files, EPUB members) are limited to 256 MiB
  decompressed. Covers are served only as sniffed raster images (never SVG/HTML).
* Static files are compiled into the binary; there is no directory listing.

## Update from the browser (W10)

Configure `libkeeper_bin` **and** a password. `/update` (or `POST /api/update` with form fields
`retry_failed=1`, `remove_missing=1`) runs `libkeeper --update <db> [--retry-failed]
[--remove-missing]`. Only one run at a time (`409` otherwise). `GET /api/update` returns
`phase` (`idle|running|done|failed`), `processed`/`total` from `PROGRESS`, the `DONE`
summary, `WARNING` lines (first 200, plus a count), other output lines and the exit code; the
HTML page polls it every second.

## Converting and Send to Kindle

Both use the desktop binary (`converter`, default `libkeeper_bin`; the Docker image includes it
and sets `LIBKEEPER_CONVERTER`), so the results are the same as in the desktop app. The server
still writes nothing to the databases or the library.

* **Convert to**: book pages and OPDS offer EPUB, KEPUB (Kobo), AZW3 (Kindle) and MOBI (old
  Kindles) for books with an EPUB or FB2 file (EPUB is preferred as the source, like the desktop
  export). The server runs `libkeeper --convert - - --from <fmt> --to <fmt>` with the library
  metadata (title, authors, series, language, year, genres, annotation), the book on stdin and
  the result on stdout; at most two at a time, 3 minutes each, books up to 64 MB. A typical FB2
  takes 0.1–0.5 s. Nothing is cached.
* **Send to Kindle**: a `[kindle]` section (see
  [`libkeeper-web.example.toml`](../web/deploy/libkeeper-web.example.toml)) adds a button to book
  pages with an EPUB, FB2, PDF, DOCX, DOC or RTF file. FB2 is converted to EPUB; an EPUB is
  written again by the converter (unscrambled fonts, shop pages and hidden watermarks removed,
  library metadata, typography; as it is when that fails or the book is fixed-layout). Both get
  `--for-kindle`: soft hyphens for ru/be/uk/pl, approximate page numbers (a page list, when the
  book has none) and a "Contents" page as the `toc` landmark (the book's own, else a generated
  one) for "Go to → Contents". Other files are sent as
  they are (Amazon does not take MOBI, AZW3, DjVu or CHM;
  50 MB per mail). The file is written to a private temporary folder, sent with
  `libkeeper --send-mail` (password in `LIBKEEPER_SMTP_PASSWORD`) and deleted. Books go only to
  the addresses in `to`, chosen from a list when there are several; the page never takes an
  address. One mail at a time.
* **Amazon's upload page**: with a converter, book pages with an EPUB or FB2 file also offer
  "EPUB for Kindle" (`/api/books/{id}/convert/kindle`, the same file Send to Kindle mails) and a
  link to <https://www.amazon.com/sendtokindle>, where it can be uploaded without e-mail settings.

## Copy to a connected reader (W16)

"Copy to reader" on book pages and for the books selected in the list copies them to an e-reader
plugged into **the computer the browser runs on** (not the server), with Chrome or Edge's File
System Access API (`static/device.js`). Choose the reader's drive once (or drop it on the button);
the browser remembers it (IndexedDB) and asks for permission again in a new session.

* The reader's kind comes from its folders, as in the desktop app (`.kobo` → Kobo, `documents` +
  `system` → Kindle, `system/config` → PocketBook, …), and can be changed in the list next to it.
  It decides where books go (Kindle `documents/`, PocketBook `Books/`, Android `Books/`…) and in
  which format: Kindle AZW3 (or its MOBI/AZW3 file), Kobo KEPUB, PocketBook and Android FB2 as it
  is, others EPUB. A PDF or DjVu file is used only when the book has no EPUB or FB2 to convert.
  "Other" copies the book's file as it is.
* Conversions come from `/api/books/{id}/convert/{target}` (without a converter only files as they
  are). File names as in the desktop app: `Author - Series N - Title.ext`, safe on FAT/exFAT.
* Kindle: the cover thumbnail for the home screen is written to `system/thumbnails/` (when the
  drive itself, not only `documents`, was chosen), and approximate page numbers ("Go to page") to
  `<name>.sdr/<name>.apnx` (next to the book when the Kindle has no `.sdr` folders), computed in
  the browser exactly as the desktop app does (`Apnx::build`). An existing `.apnx` is kept.
* Chrome refuses some folders in its picker (on Windows possibly a drive's top folder): choose the
  books folder (Kindle `documents`) and set the kind, or drag the drive from Explorer onto the button.
* **HTTPS or localhost only.** Browsers offer the API only on secure pages. On plain
  `http://192.168.x.x:8090` the button is replaced by a note. Either open the server as
  `http://localhost:8090` on the machine running it, put it behind an HTTPS reverse proxy, or (one
  computer, trusted network) add the address in `chrome://flags/#unsafely-treat-insecure-origin-as-secure`.
* Firefox and Safari have no such API; phones neither.

## UI

Server-rendered HTML (maud) + vendored htmx 2.0.4 (no build step): one "search everything" box
plus the desktop app's filters — title, author, series, genre (drop-down or name), language,
format, years published / added, added in the last N days, read / unread / opened in the app,
user and Librusec rating, group, folder of the library, annotation, keywords, text inside books
(full-text index), also in another collection, hide duplicates. As in the desktop app, two rows are
always shown (title, author, series, genre, language; years published / added, read state, hide
duplicates) and the rest is under "More filters". Debounced live filter, except the
slow ones without an index (annotation, keywords, text inside books), which search on Enter as in
the desktop app; filters a collection has no data for (Librusec rating, folders, full-text index,
other collections) are not shown;
infinite scroll, checkbox selection and "download selected as zip". **Export list**: "Add to
export list" (ticked books in the results, or the button on a book page) collects books across
searches in a cookie per collection (`lk_export`, up to 400 books; `Path` = the collection's start
page). The Export page (`/export`, linked in the header with the count) lists them (remove one,
clear) and exports them as they are or converted (EPUB, KEPUB, AZW3, MOBI, EPUB for Kindle; a
format the book already has is taken as it is, a book without EPUB/FB2 goes as it is and is noted
in `errors.txt`), in one zip (`POST /export/download`, `format=…&zip=1`) or as separate files
(downloaded one by one by `app.js` from each book's link). The list shows `added_date`
and the Librusec rating (★). The book page shows the cover (hidden by `app.js` when there is
none), `.epub` or `.fb2`/`.fb2.zip` downloads, the Librusec link and rating, the user's rating,
read mark, review and groups. `/groups` lists the user's groups (read-only; they are edited
in the desktop app). en/ru/be
(cookie `ui_lang`, else `Accept-Language`). Strings shared with the desktop app are copied
from `src/text_catalog.cpp` into `web/src/i18n.rs`. `tests/contract.rs` fails if any shared key's wording
drifts from the catalog. Genre names and categories come from `docs/genres.json` (output of
`libkeeper --genres-json`), embedded at compile time. They appear in the genre column, the book
page, the grouped genre drop-down, OPDS genre feeds and entry categories, and `/api/genres`,
which returns `code`, `name`, `category` and `count`, localized via `?lang=` or cookie/Accept-Language.
Unknown codes and free-text genres are shown unchanged. Layout adapts to phone width.

## Packaging

* systemd: [`web/deploy/libkeeper-web.service`](../web/deploy/libkeeper-web.service) with
  [`libkeeper-web.example.toml`](../web/deploy/libkeeper-web.example.toml).
* Docker (DB and library mounted read-only). Ready-made images for linux/amd64 and linux/arm64
  are published on GitHub as `ghcr.io/elsetools/libkeeper-web` (`:latest` and `:0.2.0`-style
  tags for each release, built by `.github/workflows/docker.yml`); or build it yourself:

  ```sh
  docker pull ghcr.io/elsetools/libkeeper-web:latest
  # or: docker build -f web/Dockerfile -t libkeeper-web .   # repo root: needs docs/genres.json and src/
  docker run -d -p 8080:8080 \
    -v /path/to/books.sqlite:/data/libkeeper.sqlite:ro -v /path/to/library/folder:/library:ro \
    -e LIBKEEPER_PASSWORD=change-me -e LIBKEEPER_IMMUTABLE=1 \
    ghcr.io/elsetools/libkeeper-web:latest
  ```

  The image (Debian trixie, ≈ 210 MB) also contains the desktop `libkeeper` binary, built
  without tests and run only on the command line, for converting and Send to Kindle. It listens on `0.0.0.0:8080`, so a password is mandatory. Mount the collection's own
  library folder (`settings.absoluteLibraryPath`, the folder chosen in the desktop app) at
  `/library` — `archive_path` is relative to it, so mounting a parent folder makes every
  download fail. With the database mounted read-only, set `LIBKEEPER_IMMUTABLE=1` (`1`/`true`/`yes`
  all work); the server then ignores `-wal`/`-shm`, so close the desktop app after an update (it
  checkpoints the WAL) and restart the container. Or mount the database's folder read-write instead.

* Docker Compose, one container for all collections: [`web/deploy/compose.example.yaml`](../web/deploy/compose.example.yaml)
  with [`web/deploy/libkeeper-web.collections.example.toml`](../web/deploy/libkeeper-web.collections.example.toml)
  (password in an `.env` file next to it, `docker compose up -d`).

* Zip member names without the UTF-8 flag are matched the way the desktop app stores them
  (UTF-8 when valid, otherwise CP866), so archives made by old DOS/Windows zippers work.

### ARM64 (Raspberry Pi, NAS)

rusqlite's `bundled` feature compiles SQLite from C, so cross builds need a C cross compiler:

```sh
rustup target add aarch64-unknown-linux-gnu
sudo apt install gcc-aarch64-linux-gnu
export CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER=aarch64-linux-gnu-gcc
export CC_aarch64_unknown_linux_gnu=aarch64-linux-gnu-gcc
cargo build --release --target aarch64-unknown-linux-gnu
```

Alternatives: `cargo install cross && cross build --release --target aarch64-unknown-linux-gnu`
(Docker-based, no local toolchain), a static binary with `--target aarch64-unknown-linux-musl`
via `cross`, or a multi-arch image with
`docker buildx build --platform linux/amd64,linux/arm64 -f web/Dockerfile -t libkeeper-web .`. The
published image (`ghcr.io/elsetools/libkeeper-web`) already has an arm64 variant, built on GitHub's
native arm64 runners.

## Tests

```sh
cd web
cargo test                       # unit + contract + integration tests
cargo test --release --test perf -- --ignored --nocapture   # 471k-row timing run
```

* `tests/contract.rs` checks `searchKey` against `docs/search_key_vectors.json`.
* `tests/v4.rs` adds FB2 covers (windows-1251, `xlink:`/`l:` prefixes), EPUB 2/3 (plain and
  nested in zips, with and without covers) and user data, and tests search everything, EPUB
  downloads and OPDS links, covers + ETag, `added_date` sort/filters/new arrivals, Librusec
  data, user-data filters and groups.
* `tests/v5.rs`: other formats hidden from lists, counts and OPDS; the `format` filter; downloading a
  sibling format with its MIME type; the schemaVersion check.
* `tests/web.rs` builds a fixture DB with the DDL from `schema.md` (plus FTS triggers), Cyrillic
  titles/authors, NULL sort keys, duplicates, and a library with `fb2-….zip` containing a nested
  `1006.zip` → `1006.fb2`, then drives the router with `tower::ServiceExt::oneshot`: every sort ×
  order × page size against a plain `ORDER BY`, filters with FTS on and off, byte-identical
  downloads, path traversal/symlink rejection, OPDS well-formedness, auth, rate limit, CSRF,
  i18n, and the update runner with a fake `libkeeper` script.
