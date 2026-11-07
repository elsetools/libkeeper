//! Fixture database + library for integration tests. The DDL is copied verbatim from
//! docs/schema.md; FTS triggers are defined here the way an external-content FTS5 table needs.
#![allow(dead_code)]

use std::io::Write;
use std::path::{Path, PathBuf};

use axum::body::Body;
use axum::http::{HeaderMap, Request, StatusCode};
use axum::Router;
use fb2lib_web::search_key::search_key;
use fb2lib_web::{router, AppState, Config};
use http_body_util::BodyExt;
use rusqlite::{params, Connection};
use tower::ServiceExt;

pub const SCHEMA: &str = r#"
CREATE TABLE books (
    id                    INTEGER PRIMARY KEY AUTOINCREMENT,
    title                 TEXT NOT NULL,
    author                TEXT,
    genre                 TEXT,
    series                TEXT,
    series_number         INTEGER,
    year_of_publication   INTEGER,
    year_added_to_library INTEGER,
    language              TEXT,
    archive_path          TEXT NOT NULL,
    entry_path            TEXT,
    title_lc              TEXT,
    author_lc             TEXT,
    genre_lc              TEXT,
    language_lc           TEXT,
    series_lc             TEXT,
    annotation            TEXT,
    book_size             INTEGER,
    doc_id                TEXT,
    lib_id                TEXT,
    lib_date              TEXT,
    keywords              TEXT,
    dup_key               TEXT,
    duplicate_of          INTEGER,
    UNIQUE(archive_path, entry_path)
);

CREATE TABLE authors (
    id      INTEGER PRIMARY KEY,
    name    TEXT NOT NULL UNIQUE,
    name_lc TEXT NOT NULL
);
CREATE TABLE book_authors (
    book_id   INTEGER NOT NULL,
    author_id INTEGER NOT NULL,
    position  INTEGER NOT NULL,
    PRIMARY KEY (book_id, author_id)
);
CREATE TABLE book_genres (
    book_id INTEGER NOT NULL,
    genre   TEXT NOT NULL,
    PRIMARY KEY (book_id, genre)
);

CREATE VIRTUAL TABLE books_fts USING fts5(
    title_lc, author_lc, series_lc,
    content='books', content_rowid='id', tokenize='trigram'
);

CREATE TABLE scanned_archives (
    path_to_archive TEXT PRIMARY KEY,
    fully_scanned   INTEGER NOT NULL DEFAULT 0,
    books_count     INTEGER NOT NULL DEFAULT 0,
    file_size       INTEGER NOT NULL DEFAULT -1,
    modified_time   INTEGER NOT NULL DEFAULT -1
);

CREATE TABLE settings (key TEXT PRIMARY KEY, value TEXT);

CREATE INDEX idx_books_author ON books(author_lc, title_lc);
CREATE INDEX idx_books_title ON books(title_lc, author_lc);
CREATE INDEX idx_books_genre ON books(genre_lc, author_lc, title_lc);
CREATE INDEX idx_books_language ON books(language_lc, author_lc, title_lc);
CREATE INDEX idx_books_series ON books(series_lc, series_number);
CREATE INDEX idx_books_year_publication ON books(year_of_publication, author_lc, title_lc);
CREATE INDEX idx_books_year_added ON books(year_added_to_library, author_lc, title_lc);
CREATE INDEX idx_books_dup_key ON books(dup_key);
CREATE INDEX idx_books_duplicate_of ON books(duplicate_of);
CREATE INDEX idx_book_authors_author ON book_authors(author_id);
CREATE INDEX idx_book_genres_genre ON book_genres(genre);
CREATE INDEX idx_authors_name_lc ON authors(name_lc);

CREATE TRIGGER books_ai AFTER INSERT ON books BEGIN
    INSERT INTO books_fts(rowid, title_lc, author_lc, series_lc)
    VALUES (new.id, new.title_lc, new.author_lc, new.series_lc);
END;
CREATE TRIGGER books_ad AFTER DELETE ON books BEGIN
    INSERT INTO books_fts(books_fts, rowid, title_lc, author_lc, series_lc)
    VALUES ('delete', old.id, old.title_lc, old.author_lc, old.series_lc);
    DELETE FROM book_authors WHERE book_id = old.id;
    DELETE FROM book_genres WHERE book_id = old.id;
END;
CREATE TRIGGER books_au AFTER UPDATE ON books BEGIN
    INSERT INTO books_fts(books_fts, rowid, title_lc, author_lc, series_lc)
    VALUES ('delete', old.id, old.title_lc, old.author_lc, old.series_lc);
    INSERT INTO books_fts(rowid, title_lc, author_lc, series_lc)
    VALUES (new.id, new.title_lc, new.author_lc, new.series_lc);
END;
"#;

pub fn fb2(title: &str) -> Vec<u8> {
    format!(
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\">\
         <description><title-info><book-title>{title}</book-title></title-info></description>\
         <body><section><p>{title} — текст книги.</p></section></body></FictionBook>\n"
    )
    .into_bytes()
}

fn zip_bytes(members: &[(&str, Vec<u8>)]) -> Vec<u8> {
    let mut zw = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let opts = zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    for (name, data) in members {
        zw.start_file(*name, opts).unwrap();
        zw.write_all(data).unwrap();
    }
    zw.finish().unwrap().into_inner()
}

#[derive(Default, Clone)]
pub struct B {
    pub title: &'static str,
    pub authors: &'static [&'static str],
    pub genres: &'static [&'static str],
    pub series: Option<&'static str>,
    pub series_number: Option<i64>,
    pub year: Option<i64>,
    pub added: Option<i64>,
    pub language: Option<&'static str>,
    pub archive: String,
    pub entry: String,
    pub duplicate_of: Option<i64>,
    pub annotation: Option<&'static str>,
    pub lib_date: Option<&'static str>,
}

pub struct Fixture {
    pub dir: tempfile::TempDir,
    pub db: PathBuf,
    pub lib: PathBuf,
    /// Expected .fb2 bytes per book id (for books with files).
    pub files: Vec<(i64, Vec<u8>)>,
    pub ids: std::collections::HashMap<&'static str, i64>,
}

fn insert(conn: &Connection, b: &B) -> i64 {
    let author = if b.authors.is_empty() { None } else { Some(b.authors.join(", ")) };
    let genre = if b.genres.is_empty() { None } else { Some(b.genres.join(", ")) };
    let lc = |s: &Option<String>| s.as_deref().map(search_key);
    let title_lc = search_key(b.title);
    let author_lc = lc(&author);
    conn.execute(
        "INSERT INTO books (title, author, genre, series, series_number, year_of_publication, \
         year_added_to_library, language, archive_path, entry_path, title_lc, author_lc, genre_lc, \
         language_lc, series_lc, annotation, book_size, doc_id, lib_id, lib_date, keywords, dup_key, duplicate_of) \
         VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,NULL,NULL,?18,NULL,?19,?20)",
        params![
            b.title,
            author,
            genre,
            b.series,
            b.series_number,
            b.year,
            b.added,
            b.language,
            b.archive,
            b.entry,
            title_lc,
            author_lc,
            lc(&genre),
            b.language.map(search_key),
            b.series.map(search_key),
            b.annotation,
            1000,
            b.lib_date,
            format!("{}\u{1f}{}", title_lc, author_lc.clone().unwrap_or_default()),
            b.duplicate_of,
        ],
    )
    .unwrap();
    let id = conn.last_insert_rowid();
    for (pos, a) in b.authors.iter().enumerate() {
        conn.execute("INSERT OR IGNORE INTO authors (name, name_lc) VALUES (?1, ?2)", params![a, search_key(a)])
            .unwrap();
        let aid: i64 = conn.query_row("SELECT id FROM authors WHERE name = ?1", [a], |r| r.get(0)).unwrap();
        conn.execute("INSERT INTO book_authors VALUES (?1, ?2, ?3)", params![id, aid, pos as i64]).unwrap();
    }
    for g in b.genres {
        conn.execute("INSERT INTO book_genres VALUES (?1, ?2)", params![id, g]).unwrap();
    }
    id
}

pub struct Opts {
    pub fts_valid: bool,
    pub schema_version: &'static str,
}

impl Default for Opts {
    fn default() -> Self {
        Opts { fts_valid: true, schema_version: "3" }
    }
}

pub fn fixture() -> Fixture {
    fixture_with(Opts::default())
}

pub fn fixture_with(opts: Opts) -> Fixture {
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path().canonicalize().unwrap();
    let lib = root.join("library");
    let outside = root.join("outside");
    std::fs::create_dir_all(lib.join("plain")).unwrap();
    std::fs::create_dir_all(&outside).unwrap();

    // Library files: one archive with plain members and a nested zip, plus a plain .fb2.
    let war = fb2("Война и мир");
    let yolka = fb2("Ёлка у Христа");
    let solaris = fb2("Solaris");
    let solaris2 = fb2("Solaris (copy)");
    let pure = fb2("100% Pure_Fun");
    let nested = zip_bytes(&[("1006.fb2", solaris.clone())]);
    let archive = lib.join("fb2-001000-001010.zip");
    std::fs::write(
        &archive,
        zip_bytes(&[("1001.fb2", war.clone()), ("1002.fb2", yolka.clone()), ("1004.fb2", pure.clone()), ("1006.zip", nested)]),
    )
    .unwrap();
    std::fs::write(lib.join("plain/1003.fb2"), &solaris2).unwrap();
    std::fs::write(outside.join("evil.fb2"), fb2("evil")).unwrap();
    std::os::unix::fs::symlink(outside.join("evil.fb2"), lib.join("link.fb2")).unwrap();

    let db = root.join("lib.sqlite");
    let conn = Connection::open(&db).unwrap();
    conn.pragma_update(None, "journal_mode", "WAL").unwrap();
    conn.execute_batch(SCHEMA).unwrap();
    let set = |k: &str, v: &str| {
        conn.execute("INSERT INTO settings VALUES (?1, ?2)", params![k, v]).unwrap();
    };
    set("schemaVersion", opts.schema_version);
    set("absoluteLibraryPath", lib.to_str().unwrap());
    set("collectionName", "Test library");
    set("lastScan", "2024-05-01T12:00:00");
    set("ftsValid", if opts.fts_valid { "1" } else { "0" });

    let a = archive.to_str().unwrap().to_owned();
    let mut ids = std::collections::HashMap::new();
    let mut files = Vec::new();
    let mut add = |key: &'static str, b: B, data: Option<Vec<u8>>| {
        let id = insert(&conn, &b);
        ids.insert(key, id);
        if let Some(d) = data {
            files.push((id, d));
        }
        id
    };
    add(
        "war",
        B {
            title: "Война и мир",
            authors: &["Лев Толстой"],
            genres: &["prose_classic"],
            series: Some("Эпопея"),
            series_number: Some(1),
            year: Some(1869),
            added: Some(2020),
            language: Some("ru"),
            archive: a.clone(),
            entry: "1001.fb2".into(),
            annotation: Some("Роман-эпопея."),
            lib_date: Some("2020-01-02"),
            ..Default::default()
        },
        Some(war),
    );
    add(
        "yolka",
        B {
            title: "Ёлка у Христа",
            authors: &["Фёдор Достоевский"],
            genres: &["prose_rus_classic", "short_story"],
            year: Some(1876),
            added: Some(2021),
            language: Some("ru"),
            archive: a.clone(),
            entry: "1002.fb2".into(),
            ..Default::default()
        },
        Some(yolka),
    );
    let sol = add(
        "solaris",
        B {
            title: "Solaris",
            authors: &["Stanisław Lem"],
            genres: &["sf"],
            year: Some(1961),
            added: Some(2022),
            language: Some("PL"),
            archive: a.clone(),
            entry: "1006.zip\u{1f}1006.fb2".into(),
            ..Default::default()
        },
        Some(solaris),
    );
    add(
        "solaris_dup",
        B {
            title: "Solaris",
            authors: &["Stanisław Lem"],
            genres: &["sf"],
            year: Some(1961),
            added: Some(2023),
            language: Some("pl"),
            archive: lib.join("plain/1003.fb2").to_str().unwrap().into(),
            entry: String::new(),
            duplicate_of: Some(sol),
            ..Default::default()
        },
        Some(solaris2),
    );
    add(
        "pure",
        B {
            title: "100% Pure_Fun",
            authors: &["John Doe", "Jane Roe"],
            genres: &["humor", "sf_humor"],
            language: Some("en"),
            archive: a.clone(),
            entry: "1004.fb2".into(),
            ..Default::default()
        },
        Some(pure),
    );
    add(
        "anon",
        B {
            title: "Anonymous tales",
            genres: &["Русская классика"],
            year: Some(0),
            archive: a.clone(),
            entry: "missing.fb2".into(),
            ..Default::default()
        },
        None,
    );
    add(
        "evil",
        B { title: "Evil", authors: &["Mallory"], archive: outside.join("evil.fb2").to_str().unwrap().into(), ..Default::default() },
        None,
    );
    add(
        "traversal",
        B {
            title: "Traversal",
            authors: &["Mallory"],
            archive: format!("{}/../outside/evil.fb2", lib.display()),
            ..Default::default()
        },
        None,
    );
    add(
        "symlink",
        B { title: "Symlink", authors: &["Mallory"], archive: lib.join("link.fb2").to_str().unwrap().into(), ..Default::default() },
        None,
    );
    // A series with many books for pagination, with equal sort keys to exercise the id tiebreak.
    for i in 0..25 {
        let b = B {
            title: if i % 5 == 0 { "Same title" } else { Box::leak(format!("Cycle book {i:02}").into_boxed_str()) },
            authors: if i % 3 == 0 { &["Ann Writer"] } else { &["Bob Writer"] },
            genres: &["sf"],
            series: Some("Cycle"),
            series_number: Some(25 - i),
            year: if i % 4 == 0 { None } else { Some(1990 + i % 7) },
            added: Some(2020 + i % 3),
            language: if i % 2 == 0 { Some("en") } else { None },
            archive: format!("{a}-virtual"),
            entry: format!("{i}.fb2"),
            ..Default::default()
        };
        insert(&conn, &b);
    }
    drop(conn);
    Fixture { dir, db, lib, files, ids }
}

pub fn config(f: &Fixture) -> Config {
    Config {
        db: f.db.clone(),
        bind: "127.0.0.1:0".parse().unwrap(),
        password: None,
        library_root: None,
        fb2lib_bin: None,
        immutable: false,
        pool_size: 2,
    }
}

pub fn app(f: &Fixture) -> Router {
    router(AppState::new(config(f)).unwrap())
}

pub struct Resp {
    pub status: StatusCode,
    pub headers: HeaderMap,
    pub body: Vec<u8>,
}

impl Resp {
    pub fn text(&self) -> String {
        String::from_utf8(self.body.clone()).unwrap()
    }
    pub fn json(&self) -> serde_json::Value {
        serde_json::from_slice(&self.body).unwrap_or_else(|e| panic!("bad json ({e}): {}", self.text()))
    }
    pub fn header(&self, name: &str) -> Option<String> {
        self.headers.get(name).map(|v| v.to_str().unwrap().to_owned())
    }
}

pub async fn send(app: &Router, req: Request<Body>) -> Resp {
    let r = app.clone().oneshot(req).await.unwrap();
    let status = r.status();
    let headers = r.headers().clone();
    let body = r.into_body().collect().await.unwrap().to_bytes().to_vec();
    Resp { status, headers, body }
}

pub async fn get(app: &Router, uri: &str) -> Resp {
    send(app, Request::get(uri).body(Body::empty()).unwrap()).await
}

/// Percent-encode a query value.
pub fn q(s: &str) -> String {
    percent_encoding::utf8_percent_encode(s, percent_encoding::NON_ALPHANUMERIC).to_string()
}

/// Ids of a /api/books response.
pub fn ids(v: &serde_json::Value) -> Vec<i64> {
    v["books"].as_array().unwrap().iter().map(|b| b["id"].as_i64().unwrap()).collect()
}

/// Page through /api/books with `query` and collect all ids.
pub async fn all_ids(app: &Router, query: &str, limit: usize) -> Vec<i64> {
    let mut out = Vec::new();
    let mut after: Option<String> = None;
    for _ in 0..1000 {
        let mut uri = format!("/api/books?limit={limit}&{query}");
        if let Some(a) = &after {
            uri.push_str(&format!("&after={}", q(a)));
        }
        let r = get(app, &uri).await;
        assert_eq!(r.status, StatusCode::OK, "{uri}: {}", r.text());
        let v = r.json();
        out.extend(ids(&v));
        match v["next"].as_str() {
            Some(n) => after = Some(n.to_owned()),
            None => return out,
        }
    }
    panic!("pagination did not terminate");
}

pub fn writable(db: &Path) -> Connection {
    Connection::open(db).unwrap()
}
