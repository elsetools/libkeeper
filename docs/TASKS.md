# LibKeeper — task status

Measurements: real Librusec/Libruks library (3,797 archives, 471,258 books, torrent of
17 Oct 2026), desktop machine with the library on an external drive.

## Desktop

| # | Task | Status | Result |
|---|------|--------|--------|
| — | Incremental "Update DB" | done | new/changed (size+mtime)/retry/missing plan, keeps "year added" |
| — | Windowed table model | done | RAM 2.8 GB → ~25 MB for 471k rows; first screen < 1 ms |
| S1 | Native zip reader (zlib) instead of `unzip` | done | 3.8× faster per thread (2.9 s vs 11.1 s, 320 books); CRC-checked; salvages archives without central directory; removes the 30 s `waitForFinished()` timeout that silently truncated reads (that lost book 81280) |
| S2 | Write results per archive in one transaction | done | bounded memory; Stop commits, Cancel rolls back (indexes/FTS included) |
| S3 | Queries on a background thread | done | own connection, stale results dropped |
| S4 | FTS5 trigram index | done | author "стругацк" 255 → 2 ms, title "войн" 265 → 20 ms |
| S5 | `authors` / `book_authors` / `book_genres` + translated genres | done | genre drop-down with counts; 324 codes in en/ru/be cover 99.8 % of genre entries |
| S6 | Duplicate detection | done | 6,466 non-preferred copies; "Hide duplicates" 76 ms |
| S7 | More metadata | done | series number, annotation (tooltip), size, document id, Librusec id/date; `%seqnum` `%authors` `%lang` `%id` |
| S8 | Headless CLI | done | `--update --rebuild --import-inpx --verify-inpx --vacuum --genres-json` |
| S9 | Compact database | done | Tools → Compact / `--vacuum` |
| S10 | Background export, `.fb2.zip` | done | |
| S11 | Remember UI state | done | geometry, columns, sort, filters |
| S12 | Remove `BooksFilterProxyModel` | done | PROMPT.txt updated |
| — | INPX import / verify | done | verify found exactly 1 missing book (81280) in the existing DB |
| — | Year filters use the sort indexes | done | sort indexes carry `id` + both year columns (layout 2, rebuilt once in ≈ 12 s, size unchanged): "published from 2015" 806 → 56 ms, genre sort + year 746 ms → index scan; bounds that exclude nothing are skipped ("added 2026" 460 → 150 ms) |

Notes
- First open of an existing database migrates it to schema v3 (≈ 1–1.5 min for 471k books,
  with progress). The file grows to ≈ 850 MB (search columns, sort indexes, full-text index).
- Genre names without an established translation (worth a native-speaker review):
  `det_cozy`, `nsf`, `family`, `equ_history`, `foreign_desc`, `popular_business`, `story`.

## Features imported from other managers (MyHomeLib, Libruks, mylibrary) — schema v4

| Feature | Status | Notes |
|---|---|---|
| Covers | done | desktop details panel (loaded off the GUI thread), web book page, OPDS image links |
| Ratings, read marks, notes, groups (Favorites) | done | keyed by `book_key`, survive rescans and full rebuilds; JSON backup/restore |
| Librusec rating | done | from INPX LIBRATE; hollow stars in the Rating column |
| Search everything | done | `пуш евг` → «Евгений Онегин»; FTS5 MATCH, same in web (`q`) |
| Open in reader | done | system default or a command per format (`%f`) |
| New arrivals | done | `added_date` = Librusec date (INPX) or first seen; "added in last N days", OPDS `/opds/new` |
| lib.rus.ec link | done | details panel, context menu, web |
| Export as EPUB / Kindle (AZW3, MOBI) | done | external converter (`ebook-convert %in %out` by default, ≈ 2 s per book); Settings → Export as, or right-click → Export as; EPUB books convert to Kindle formats too |
| Native converter (EPUB, AZW3, MOBI) | done | built in, no Calibre needed (`builtin` is the new default converter command; `ebook-convert %in %out` still works): FB2/EPUB → book model → EPUB 3 / KF8 / MOBI 6 (KF8 and MOBI writers ported from Calibre, GPLv3); 2–35 ms per text book, ≈ 0.1–1 s for 2–34 MB illustrated ones, vs 0.6–6.5 s with `ebook-convert`; outputs verified with Calibre (`ebook-meta`, `ebook-convert` round trips, `--inspect-mobi`) on Librusec books |
| Write corrections into exported .fb2 | done | rewrites `<title-info>` only when DB metadata differs |
| Edit book details, rename/merge authors and series | done | `user_edits`, `author_aliases`, `series_aliases`; re-applied on rescan; "undo my corrections" |
| Saved searches + more filters | done | annotation/keywords (`fold()` SQL function, full scan), format, ratings, read, group |
| EPUB indexing | done | plain and inside zips (nested), OPF metadata + cover |
| Collections (were "library profiles") | done | per collection: DB, library folder, export folder/template/format, presets; old profile settings converted on first start. Collections button: show several collections in one list (toggles; Collection column, merged sort, genre counts added up, groups matched by name); one is active (Update, Tools, export settings). Same DB file or same/nested book folder → never open together, with a warning |
| PDF, DjVu, MOBI, AZW3, RTF, DOC, DOCX, CHM | done | indexed as plain files (schema v5): embedded metadata where the format has it, else "Author - Title - Year" from the file name; covers (PDF page 1, MOBI/AZW3, DOCX thumbnail, DjVu via `ddjvu` if installed); page count; reader command per format; exported/opened as they are |
| One book, several formats | done | same file name (or same title + author) in one folder = one row ("epub, pdf"), preferred EPUB > FB2 > AZW3 > MOBI > DOCX > PDF > DjVu > RTF > DOC > CHM; Open as ▸, formats in the details panel; Kindle export picks the EPUB/FB2 file; combine/separate by hand (`format_links`, survives rescans) |
| Folder filter, add books | done | "All folders" filter (sub-folders of the collection); Tools/Collections → Add books… or drag & drop files/folders on the window: copied into a folder of the collection, then Update |
| Statistics, book list export (HTML/CSV) | done | Tools menu |
| INPX auto-update | done | newest `.inpx` next to the library applied after each update (once per file); `--sync-inpx`; 471,221 books dated in 27 s |
| Moved library | done | `archive_path` relative to the library root; Tools → Library folder moved…, prompt on open |

v3 → v4 migration on the real DB: 17 s.

Size (index layout 4): dropped `dup_key` (+ index, duplicates grouped by `title_lc, author_lc`) and the
genre/language sort indexes: 871 → 658 MB (705 MB after the INPX data is filled in). Cost: sorting the
whole table by genre/language 145 → 785 ms in the desktop, a 50-row web page sorted by genre ≈ 120 ms.
Layout 5 (Libruks-style, no sort indexes): 705 → 472 MB with INPX data; whole-library sorts
0.56–0.69 s, searches/filters unchanged (FTS), web pages ≈ 120 ms. Portable: the `fold()` SQL function
is only used where Qt uses the system SQLite (`LIBKEEPER_SQLITE_FUNCTIONS`, default on for Linux);
elsewhere annotation/keyword filters run in C++.
On btrfs, per-file zstd compression stores it in ≈ 236 MB (`btrfs property set <db> compression zstd`
+ `btrfs filesystem defragment -czstd <db>`).

## Cross-collection features, devices, packaging

| Feature | Status | Notes |
|---|---|---|
| Double click opens a book; reading history | done | `user_books.opened_at/open_count`; Read filter "Opened in the app" (always shown), date in the book details, in user-data backup |
| "Also in another collection" | done | `CollectionInsights` (background, ≈ 3.6 s for Librusec + Books); column, details row, filter; title + author keys (`BookMatching`) |
| Genre suggestions | done | same folder, same author (all collections), folder names, title words; details link + bulk dialog; 708 of 1,719 genre-less books get one |
| Folder watching | done | QFileSystemWatcher, incremental update on a separate connection, also on start; safe removal limit |
| Identical files | done | format+size, then SHA-1; loose files to trash, one copy always kept |
| Send to Kindle by e-mail | done | `SmtpMailer` (STARTTLS/SSL, PLAIN/LOGIN, streaming); FB2 → EPUB |
| Send to connected devices | done | `ReaderDevices`: Kindle (AZW3 + 500 px thumbnails), Kobo, PocketBook (FB2), Nook, Sony, Android/MTP via GVFS; books on device, eject |
| Full-text search (PDF/DjVu text layers) | done | `FullTextIndex`, separate `<db>.fulltext.sqlite`; Books folder: 903 of 1,701 books have text, 634 MB, searches 1–5 ms |
| Packaging | done | AppImage (built), Windows/macOS scripts, GitHub workflow — [packaging.md](packaging.md) |
| Column menu | done | right-click the header |
| Collection = database | done | Collections menu (first button): new collection, open a database as a collection, update (F5), collection settings window (name, books folder, database file, auto-indexing, re-index); a moved books folder is relocated (sampled check) or re-indexed |
| Settings in tabs | done | General (theme, language, export), E-mail (Send to Kindle), Apps (readers, converter) |
| Device status like calibre | done | USB vendor/product ids from calibre's drivers (Linux sysfs) + mounted volumes; button always shows: none / connected (green) / plugged in but not mounted (amber, Mount via udisksctl / gio); Export → to the device; send marked books |
| KEPUB for Kobo | done | built-in converter `kepub` (koboSpan sentences, book-columns/book-inner); Kobo devices get `.kepub.epub` from EPUB/FB2; export format too |
| Library catalog e-book | done | `LibraryCatalog`: by author / series / genre, annotations, ≤ 2,000 covers; FB2 → EPUB/KEPUB/AZW3/MOBI; Tools, Devices menu, `--catalog` CLI; 50k books ≈ 1 s without covers |
| Collection picker in the Collections menu | done | the toolbar combo is gone; with several collections the button reads "Collections: <active>" |
| Location and Opened in details only | done | no longer table columns (still sortable internally for the reading history) |
| Language filter lists the library's languages | done | editable list: "ru — русский (400 704)", most books first, counts of every shown collection; other spellings folded into their code (rus, ru-ru, ру → ru; sp → es; ua → uk; bul, български → bg; `LanguageCodes`), and the filter finds them too; typing still works |
| Window icon | done | PNGs built into the program (`qt_add_resources`), so `./build/libkeeper` shows it too |
| Renamed fb2lib → LibKeeper | done | settings copied from the old folder, `FB2LIB_*` variables and `fb2lib-userdata` backups still accepted — [packaging.md](packaging.md) |

## Web interface (Rust, `web/`) — see [web.md](web.md)

| # | Task | Status |
|---|------|--------|
| W0 | Schema contract [`schema.md`](schema.md) + shared test vectors | done |
| W1 | axum skeleton, read-only pool, config | done |
| W2 | `/api/books` filters, sorts, keyset pagination | done (worst case ≈ 90 ms on synthetic data) |
| W3 | Book details + download (`.fb2` / `.fb2.zip`), path safety | done; byte-identical to `unzip` on real archives |
| W4 | Facets: genres, languages, authors, series | done |
| W5 | HTML UI (htmx), en/ru/be | done |
| W6 | OPDS 1.2 catalog | done (not yet tried in a real e-reader app) |
| W7 | Auth, rate limit (per visitor behind a trusted proxy via X-Forwarded-For), CSRF, security headers | done |
| W8 | Dockerfile, systemd unit, published image | done; image built and run against the real collections (Compose, everything read-only); published to ghcr.io/elsetools/libkeeper-web (amd64 + arm64) by `.github/workflows/docker.yml` on version tags |
| W9 | Contract tests | done |
| W10 | "Update library" from the browser via the CLI | done |
| W11 | Several collections in one server (`[[collections]]` / repeated `--db`, `/c/<id>/…`, switcher, `/opds` lists them) | done |
| W12 | Desktop filters on the web: annotation, keywords, added in last N days, Librusec rating, folder, opened in the app, genre by name, full-text index, also in another collection | done; "also in" built in ≈ 1.5 s for 473k books, then cached |
| W13 | Zip members with CP866 names (no UTF-8 flag), `LIBKEEPER_IMMUTABLE=1` | done |
| W14 | Convert to EPUB / KEPUB / AZW3 / MOBI on the web and in OPDS (`libkeeper --convert`); the Docker image includes the desktop binary | done; 72/72 random real books converted, ≈ 0.13 s each |
| W15 | Send to Kindle from the web (`[kindle]`, configured addresses only, FB2 → EPUB) | done; checked end to end against a local SMTP sink |
| W16 | Copy books to a reader plugged into the browser's computer (Chrome/Edge File System Access API; HTTPS or localhost) | done |
| W17 | Export list: add books from searches and book pages, then export them as they are or converted, in one zip or as separate files | done |

v4 → v5 migration on the real DB (471k books): 1.3 s. Showing a second collection next to Librusec
costs ≈ 0.25 s per whole-library sort (sort keys for the merge).

## Converter fixes from epubQTools

epubQTools (AGPL-3.0, `other/epubQTools`) fixes EPUBs for Kindle. Its ideas are reimplemented
here, not ported (the web server runs the converter for remote users; AGPL code would need the
source offered to them).

| Idea | Status |
|---|---|
| Pop-up notes: FB2 note links `epub:type="noteref"`, notes `<aside epub:type="endnote">` starting with their back link (Send to Kindle shows such asides in pop-ups) | done |
| Author sort (`file-as` "Surname, Given names") from FB2 `last-name` / EPUB `file-as`, carried to the library's spelling, else the last word | done (EPUB, KEPUB; AZW3/MOBI have no field for it) |
| No-break space after one-letter words (ru, be, uk, pl), not in `pre`/`code`, not at a block end | done |
| Unscramble obfuscated fonts (`encryption.xml`, IDPF and Adobe; the other algorithm and every identifier are tried) | done; a real Adobe-obfuscated book from the library came out with valid fonts |
| Send to Kindle: EPUBs go through the converter (fonts, metadata, typography), as they are if it fails or the book is fixed-layout; FB2 before PDF/DOCX on the desktop as on the web | done |
| Hyphenation with soft hyphens + `hyphens: manual` (Liang, LibreOffice patterns for ru/be/uk/pl built in; `--hyphenate auto\|yes\|no`): AZW3 by default, Send to Kindle EPUBs always; EPUB/KEPUB downloads not (those readers hyphenate themselves) | done; 22 MB FB2 → AZW3 in ≈ 1 s either way. Not tried on a device. Send to Kindle EPUBs drop `lang` from `<html>`/`<body>` (epubQTools' trick: a Kindle ignores soft hyphens in a language it has no dictionary for); `dc:language` stays |
| Approximate page list: EPUB `page-list` + NCX `pageList` for Send to Kindle (a page every 29 lines of 68 characters, every document starts one; the publisher's page list is kept), APNX for USB Kindles (desktop copy, web copy, `libkeeper --apnx`) | done; APNX from the browser and the desktop byte-identical on real Amazon MOBI/AZW3 files. Not tried on a device |
| Remove shop pages (calibre `jacket.xhtml`, empty / watermark info pages, purchase-details tables, Wolne Lektury fundraising and 1% pages) and hidden watermarks at the end of a page | done (EPUB input, every output); none found in 69 books of this library |
| "Contents" landmark for Send to Kindle ("Go to → Contents"): the EPUB's own contents page (guide / landmarks, else a page of mostly links to ≥ 80 % of the TOC's documents), else a generated one; AZW3 uses the own page instead of adding an inline TOC | done; found in most of 69 library EPUBs, prefaces linking to every chapter are not taken |
| CSS repairs (unusual spaces, missing semicolons, `size`/`marks` outside `@page`, `src` outside `@font-face`, property typos), empty `<title>`, TOC entries without a title, `amzn-*` attributes, thin space after a space, image `width: 100%` with `max-width` | done |
| Amazon's upload page as an alternative to e-mail: desktop "Save for Amazon's upload page…" (prepared files to a folder, opens the page), web "EPUB for Kindle" + link | done |

## Ideas from calibre (not done)

calibre (GPLv3, sources in `other/calibre`) has these features that libkeeper does not. Ordered by
how useful they look for this library; effort is a rough guess.

| Idea | What it gives | calibre reference | Effort |
|---|---|---|---|
| Metadata and cover download | fill missing authors/series/genres/annotations/covers from Google Books, Open Library; Fantlab / LitRes for Russian books; review before applying | `src/calibre/ebooks/metadata/sources/` | medium–large |
| Tag browser / side tree | browse by author, series, genre, language, rating, group in a collapsible tree with counts; click to filter | `gui2/tag_browser/` | medium |
| Search language | `author:Толстой and (genre:sf or rating:>=4) and not read:yes`, saved searches | `library/db/search.py` | medium |
| Virtual libraries | a saved search shown as its own "library" tab (e.g. "unread SF") | `gui2/library/` | small (on top of presets) |
| Highlights and notes import | Kindle "My Clippings.txt", KOReader `.sdr/metadata.*.lua`, PocketBook `books.db` → notes per book | `devices/kindle/apnx`, plugins | medium |
| KOReader reading-progress sync | read position/percentage from KOReader sidecars (or kosync server) → Read/progress columns | KOReader plugin | medium |
| Reading progress from devices | Kobo `KoboReader.sqlite`, PocketBook `explorer-3.db` → "read" marks | `devices/kobo/driver.py` | medium |
| "On device" column | mark books already on the connected reader (match by title + author or file name) | `gui2/device.py` | small |
| Kobo cover cache | write the cover thumbnails Kobo keeps in `.kobo-images` so sideloaded books show covers at once | `devices/kobo/driver.py` | small |
| Windows MTP (WPD) | Android phones and new Kindles on Windows | `devices/mtp/windows/` | large |
| Edit book / polish | fix EPUB metadata in the file, embed fonts, subset fonts, smarten punctuation, remove unused CSS | `ebooks/oeb/polish/` | medium–large |
| More conversion inputs | DOCX/RTF/HTML/TXT → EPUB natively (today FB2/EPUB only) | `ebooks/conversion/plugins/` | large |
| PDF output | print a FB2/EPUB as PDF (Qt can render HTML to PDF) | `ebooks/pdf/` | medium |
| Wireless device connection | calibre's "smart device app" protocol, or a simple upload page in the web server for phones | `devices/smart_device_app/` | medium |
| Content server write access | upload books and edit metadata from the browser | `srv/` | medium |
| Duplicate finder by content | fuzzy title/author duplicates across formats and editions (we have byte-identical + "also in") | Find Duplicates plugin | small–medium |
| News download (RSS → e-book) | periodic e-books of news sites sent to the reader | `web/feeds/` | large |
| Custom columns | user-defined columns (text, number, yes/no, date) per collection | `library/field_metadata.py` | medium |
| Book jacket | a first page with title, series, rating, tags and annotation inserted on conversion | `ebooks/oeb/transforms/jacket.py` | small |
| Heuristic processing | fix broken paragraphs, scene breaks, italics in poorly made books on conversion | `ebooks/conversion/utils.py` | medium |

## Open

- Windows MTP devices (WPD API) and Kobo cover cache are not handled.
- Try the OPDS catalog (now with covers and groups) in KOReader / PocketBook / FBReader.
- Build and run the Docker image.
