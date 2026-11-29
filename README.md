# LibKeeper

A desktop manager for large e-book libraries — hundreds of thousands of books, in zip archives or
plain folders — with a read-only web interface and OPDS catalog. Built for Librusec / Flibusta-style
collections (FB2 in zip archives with INPX indexes), and handles EPUB, PDF, DjVu, MOBI, AZW3, DOCX
and other formats too.

Qt 6 / C++20 desktop app, Rust web server, SQLite database. Linux, Windows and macOS.
Interface in English, Russian and Belarusian.

## Features

### Library

- Indexes FB2, EPUB, PDF, DjVu, MOBI, AZW3, RTF, DOC, DOCX and CHM — loose or inside zip archives
  (nested zips too). Reads embedded metadata and covers; falls back to "Author - Title - Year" file
  names.
- Made for big libraries: tested on a 471,000-book Librusec library, where the table loads only
  the rows on screen (about 25 MB of memory) and author or title searches take milliseconds
  (SQLite full-text index).
- Incremental updates (new, changed and missing files), folder watching, INPX import and
  verification, automatic enrichment from the newest `.inpx` next to the library.
- Several **collections** (each with its own database and folder), shown one at a time or together.
- One book in several formats is one row; duplicates and identical files are detected.

### Finding books

- Search everything at once (`пуш евг` → «Евгений Онегин»), or filter by author, title, series,
  genre (translated genre names), language, year published / added, format, rating, read state,
  folder, annotation and keywords.
- Saved searches, "new arrivals", groups (Favorites and your own).
- Full-text search inside PDF and DjVu text layers (separate index).

### Your data

- Ratings, read marks, notes and groups survive rescans and full rebuilds; JSON backup / restore.
- Edit book details, rename or merge authors and series; corrections are re-applied after rescans and
  can be written into exported FB2 files.

### Reading and devices

- Open in the system reader or a command per format.
- Export with a file-name template, as `.fb2`, `.fb2.zip`, or converted with the **built-in
  converter** to EPUB 3, KEPUB (Kobo), AZW3 or MOBI (Kindle) — no Calibre needed (Calibre's
  `ebook-convert` still works if you prefer it). Pop-up notes, unscrambled shop fonts, shop
  pages and hidden watermarks removed, and for Kindle hyphenation of Russian, Belarusian,
  Ukrainian and Polish text (soft hyphens), page numbers and a "Contents" page.
- Send to Kindle by e-mail (SMTP), or save the prepared EPUBs for Amazon's upload page.
- Connected readers (Kindle, Kobo, PocketBook, Nook and others, recognised by USB ids like
  calibre): status, send marked books in the format each device wants (Kindle: with cover
  thumbnails and page numbers).
- Library catalog as an e-book (by author, series or genre, with covers and annotations).

### Web and OPDS

See [docs/web.md](docs/web.md); the server is in `web/`.

- Browse, search with the same filters as the desktop app, and download from a browser or an
  OPDS reader app (KOReader, PocketBook, FBReader…).
- One server for all your collections (switch between them on the page; `/opds` lists them).
- Read-only: the desktop app stays the only writer. Password required when not on localhost.
- Convert to EPUB, KEPUB (Kobo), AZW3 or MOBI (Kindle) on download, also from OPDS readers, and
  Send to Kindle by e-mail or Amazon's upload page — with the desktop app's converter (included
  in the Docker image).
- Copy books to a reader plugged into your computer, in the format it reads (Chrome or Edge;
  the page must be HTTPS or localhost).
- Export list: gather books from several searches, then download them all as they are or
  converted, in one ZIP or as separate files.
- Can start a library update through the desktop app's command line.

## Download

Packages are on the [Releases](https://github.com/elsetools/libkeeper/releases) page:

| System | File |
| --- | --- |
| Windows 10/11 (x64) | `libkeeper-<version>-setup-msvc-x64.exe` (installer) or `…-windows-msvc-x64.zip` (unzip and run) |
| macOS 12+ (Apple Silicon and Intel) | `libkeeper-<version>-macos-universal.dmg` |
| Linux (x86_64) | `libkeeper-<version>-x86_64.AppImage` — `chmod +x` and run |

The packages are not code-signed yet:

- **Windows:** SmartScreen says "Windows protected your PC" → *More info* → *Run anyway*.
- **macOS:** the first time, right-click the app → *Open* → *Open*.

## Getting started

1. Start LibKeeper and create a collection: pick the folder with your books and where to keep the
   database (one `.sqlite` file).
2. Press **Update** — the first scan of a large library takes a while; later updates only read what
   changed. If the library came with an `.inpx` file, import it (Tools) for dates and ratings.
3. Search, filter, select books and export, open or send them.

Settings are stored in the per-user config folder. `LIBKEEPER_SETTINGS=<file>` overrides it, and a
`settings.ini` in the folder LibKeeper is started from is used instead (portable setups).

## Command line

Everything the update needs runs without a window — for scripts, cron or the web server:

```sh
libkeeper --rebuild library.sqlite /path/to/books     # first full scan
libkeeper --update library.sqlite                     # incremental update
libkeeper --import-inpx library.sqlite lib.inpx /path/to/books
libkeeper --catalog library.sqlite catalog.epub --group author
libkeeper --convert book.fb2 book.kepub.epub              # one book: EPUB, KEPUB, AZW3 or MOBI
libkeeper --licenses                                  # licenses of built-in hyphenation patterns
libkeeper --apnx book.azw3 book.apnx                  # approximate page numbers for a USB Kindle
libkeeper --help                                      # all commands
```

On Windows use `libkeeper-cli.exe` (a console program); on macOS
`libkeeper.app/Contents/MacOS/libkeeper`. Progress is printed as `PROGRESS` / `STAGE` / `DONE`
lines.

## Building from source

Requirements: CMake 3.21+, a C++20 compiler, Qt 6.5+ (Widgets, Sql, Network, Concurrent; Qt PDF
optional, for PDF covers and text), zlib; on Linux also SQLite 3.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build        # tests
./build/libkeeper
```

Ubuntu/Debian packages: `qt6-base-dev qt6-pdf-dev zlib1g-dev libsqlite3-dev cmake ninja-build`.
Optional at run time: `ddjvu` (DjVu covers), `pdftotext` (PDF text for full-text search).

Web server:

```sh
cd web && cargo build --release
./target/release/libkeeper-web --db ~/library.sqlite      # http://127.0.0.1:8080
```

Packages (AppImage, Windows zip/installer, macOS dmg) are built by the scripts in `packaging/`
and by the [release workflow](.github/workflows/release.yml), which runs on version tags — see
[docs/packaging.md](docs/packaging.md).

## Documentation

| Document | Contents |
| --- | --- |
| [docs/TASKS.md](docs/TASKS.md) | what is done, measurements, ideas and open items |
| [docs/schema.md](docs/schema.md) | database schema (the contract between the app and the web server) |
| [docs/web.md](docs/web.md) | web interface and OPDS: options, deployment, Docker |
| [docs/packaging.md](docs/packaging.md) | building packages for Linux, Windows and macOS |

## Formerly fb2lib

LibKeeper was called fb2lib until it handled more than FB2. Settings, databases, user-data
backups and `FB2LIB_*` environment variables carry over; the Windows installer upgrades an
installed fb2lib in place.

## License

GPL-3.0 — see [LICENSE](LICENSE). The KF8 / MOBI writers are ported from
[calibre](https://calibre-ebook.com) (GPLv3).
