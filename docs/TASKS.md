# fb2lib — task backlog

## 1. Web interface

### Decision: Rust (recommended) vs C++

The desktop app and the web server only need to share **the SQLite schema**, not code.
The schema is the contract (`settings.schemaVersion`, currently `2`). The DB now runs in WAL
mode, so a web server can read while the desktop app writes.

| | Rust (axum + rusqlite + `zip` crate) | C++ (Qt HttpServer, reuse `BookDatabase`/`ArchiveScanner`) |
|---|---|---|
| Safety of a network-facing service | memory-safe by default | manual; one parsing bug = remote crash/RCE |
| Web ecosystem (routing, auth, TLS, templates, OPDS/XML) | mature (axum, tower, askama, quick-xml) | QHttpServer is minimal; you write middleware yourself |
| Reading books from zip | `zip` crate, in-process, streams | today spawns `unzip` per request |
| Deployment (NAS / Raspberry Pi / Docker) | one static binary, easy ARM cross-compile | needs Qt runtime on the server |
| Code reuse with desktop app | none (re-implement ~300 lines of query + zip logic) | direct reuse |

**Recommendation: Rust.** The part that would be reused from C++ is small: building SQL from a
filter, and reading a nested zip entry. A web server is exposed to the network, and that is
where Rust's safety and libraries pay off. Pick C++/QHttpServer only if a single codebase
matters more than that.

Scope of v1: **read-only browse + download + OPDS**. Scanning stays in the desktop app (see S8
for a headless CLI the web server can trigger later).

### Tasks

| # | Task | Acceptance criteria |
|---|------|---------------------|
| W0 | Document schema contract (`docs/schema.md`): tables, `*_lc` search columns, `searchKey()` folding rule (Unicode lower + `ё→е`), `entry_path` 0x1F chain, `schemaVersion` | Doc merged; web server refuses `schemaVersion` it doesn't know |
| W1 | Skeleton `web/` (Cargo): axum + tokio, config (db path, library root, bind addr, default `127.0.0.1`), read-only SQLite pool (`?mode=ro`, `PRAGMA query_only=1`) | `cargo run` serves `/health` with book count |
| W2 | `GET /api/books` — filters title/author/genre/lang/year ranges, sort column + order, **keyset pagination** (`after=<sort key, id>`, `limit≤200`) using the same indexes as desktop | 471k-row DB: any page < 50 ms; results identical to desktop for shared test vectors |
| W3 | `GET /api/books/{id}` and `/download` — stream `.fb2` (or `.fb2.zip`) from archive incl. nested zip chain; reject paths outside library root | Downloads match desktop export byte-for-byte; path traversal test passes |
| W4 | Facets: `/api/genres`, `/api/languages`, `/api/authors?prefix=` (needs S5 tables, or `GROUP BY` fallback) | Genre list with counts < 100 ms |
| W5 | HTML UI: server-rendered (askama) + htmx: live filter (debounced), infinite scroll, checkbox selection, "download selected as zip"; en/ru/be strings exported from `text_catalog.cpp` to JSON | Works on phone width; no JS framework build step |
| W6 | **OPDS 1.2 catalog** `/opds`: search, by author, by genre, by series, "new arrivals" (`year_added` / `lastScan`) | Browsable from KOReader / PocketBook / FBReader |
| W7 | Security: optional basic auth or single password, rate limit, `X-Content-Type-Options`, no directory listing | Auth on by default when bound to non-localhost |
| W8 | Packaging: systemd unit, Dockerfile (DB + library mounted read-only), ARM64 build in CI | `docker run` with two volumes serves the library |
| W9 | Contract tests: C++ test creates a fixture DB → Rust tests query it with the same filters | CI fails if folding/sorting diverges |
| W10 | (later) "Update library" button in web → runs `fb2lib --update` (S8) and shows progress | Rescan from browser works |

## 2. Desktop improvements (suggestions)

Ordered by value/effort.

- **S1. Read zips natively instead of spawning `unzip`.** The scanner starts one process per
  book (~471k `unzip -p` calls for Librusec). minizip/libzip/QuaZip, or a ~200-line central
  directory reader + zlib inflate, would make full scans several times faster and drop the
  `unzip` dependency. It would also let us **salvage truncated nested zips**: e.g.
  `fb2-081178-081973.zip :: 81280.zip` has no central directory, but the whole compressed
  FB2 is present after the local header and can be read from there.
- **S2. Write scan results in batches per archive** instead of holding every book in RAM
  until the end. Saves memory, and a crash no longer loses the whole scan. "Cancel" can still
  discard everything via a staging table.
- **S3. Run filter/sort queries in a worker thread.** They take 80–260 ms on 471k rows. That
  is fine with the 250 ms debounce, but it still blocks the UI thread.
- **S4. FTS5 full-text index** (trigram tokenizer) for title/author/series → `contains`
  search in a few ms, plus one "search everything" box.
- **S5. Normalize authors and genres** into `authors`/`book_authors`, `genres`/`book_genres`.
  This enables a genre drop-down with **translated genre names** (the open item in PROMPT.txt),
  author lists, and counts per genre. The web facets (W4) need it too.
- **S6. Duplicate detection:** the same book appears in several archives. Use FB2
  `document-info/id` + title/author hash, and add a "hide duplicates" toggle.
- **S7. More metadata:** series number (`sequence@number` → `%seqnum` export placeholder),
  annotation, file size, FB2 document id, cover thumbnail on demand.
- **S8. Headless CLI** `fb2lib --update <db>` / `--rebuild` for cron/systemd timers and for the
  web server (W10).
- **S9. "Compact database" action (VACUUM).** The new search columns and indexes grew the
  Librusec DB from 239 MB to 553 MB; VACUUM after the one-time migration reclaims some of it.
- **S10. Export in a background thread** with optional `.fb2.zip` output and a "send to
  e-reader" target folder.
- **S11. Remember UI state:** column widths, sort column, last filters.
- **S12. Clean up `BooksFilterProxyModel`**: the main window no longer uses it (SQL filtering
  replaced it). It is kept only because PROMPT.txt and `tst_scan_distribution` reference it.
  Remove it or update the spec.
