# fb2lib — task status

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
| W7 | Auth, rate limit, CSRF, security headers | done |
| W8 | Dockerfile, systemd unit | written; Dockerfile not built here (no docker) |
| W9 | Contract tests | done |
| W10 | "Update library" from the browser via the CLI | done |

## Open

- Try the OPDS catalog in KOReader / PocketBook / FBReader.
- Build and run the Docker image.
- Optional: smaller DB (drop the tie-breaker columns from sort indexes) if disk matters more
  than ~80 ms sorts.
