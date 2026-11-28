//! Several collections in one server, and the desktop filters added to the web UI / API:
//! annotation, keywords, added in the last N days, Librusec rating, folder, "opened in the app",
//! genre names, full-text index, "also in another collection".
mod common;

use axum::http::StatusCode;
use common::*;
use libkeeper_web::config::CollectionConfig;
use libkeeper_web::{router, AppState};

fn two_collections(a: &Fixture, b: &Fixture) -> axum::Router {
    let mut c = config(a);
    c.collections = vec![
        CollectionConfig { db: a.db.clone(), name: Some("Main library".into()), ..Default::default() },
        CollectionConfig { db: b.db.clone(), id: Some("mine".into()), name: Some("My books".into()), ..Default::default() },
    ];
    router(AppState::new(c).unwrap())
}

/// A book only collection `b` has, in a sub-folder.
fn add_own_book(b: &Fixture) -> i64 {
    let conn = writable(&b.db);
    insert(
        &conn,
        &B {
            title: "Only here",
            authors: &["Solo Writer"],
            genres: &["detective"],
            archive: "docs/manuals/only.fb2".into(),
            annotation: Some("Руководство по ЭКСПЛУАТАЦИИ"),
            ..Default::default()
        },
    )
}

#[tokio::test]
async fn several_collections_one_server() {
    let a = fixture();
    let b = fixture();
    let own = add_own_book(&b);
    let app = two_collections(&a, &b);

    // Each collection under /c/<id>; ids from the configured id or the name.
    let main = get(&app, "/c/main-library/api/books?limit=500").await;
    assert_eq!(main.status, StatusCode::OK, "{}", main.text());
    let mine = get(&app, "/c/mine/api/books?limit=500").await;
    assert_eq!(mine.status, StatusCode::OK);
    assert!(ids(&mine.json()).contains(&own));
    assert_eq!(ids(&mine.json()).len(), ids(&main.json()).len() + 1);
    assert_eq!(get(&app, "/c/nope/api/books").await.status, StatusCode::NOT_FOUND);

    // Old unprefixed URLs keep answering for the first collection.
    assert_eq!(ids(&get(&app, "/api/books?limit=500").await.json()), ids(&main.json()));

    // Downloads and covers resolve against the right collection's library.
    let r = get(&app, &format!("/c/mine/api/books/{}", a.ids["war"])).await;
    assert_eq!(r.status, StatusCode::OK);
    let d = r.json();
    assert!(d["cover_url"].as_str().unwrap().starts_with("/c/mine/books/"), "{d}");
    let dl = d["files"][0]["download_url"].as_str().unwrap().to_owned();
    assert!(dl.starts_with("/c/mine/api/books/"), "{dl}");
    let r = get(&app, &dl).await;
    assert_eq!(r.status, StatusCode::OK);

    // HTML: links stay inside the collection; the switcher lists both.
    let html = get(&app, "/c/mine").await.text();
    assert!(html.contains(r#"href="/c/mine/book/"#), "book links not prefixed");
    assert!(html.contains(r#"hx-get="/c/mine""#), "filter form not prefixed");
    assert!(html.contains(r#"<nav class="collections""#));
    assert!(html.contains(r#"<a href="/c/main-library">Main library</a>"#), "switcher");
    assert!(html.contains(r#"aria-current="page">My books<"#));
    let rows = get(&app, "/c/mine/rows?limit=1").await.text();
    assert!(rows.contains("/c/mine/rows?"), "infinite scroll link not prefixed: {rows}");
    let page = get(&app, &format!("/c/mine/book/{}", a.ids["war"])).await.text();
    assert!(page.contains(r#"href="/c/mine/api/books/"#));

    // OPDS: /opds lists the collections; a collection's feed links inside it.
    let root = get(&app, "/opds").await.text();
    assert!(root.contains(r#"href="/c/main-library/opds""#) && root.contains(r#"href="/c/mine/opds""#), "{root}");
    assert!(root.contains("<title>My books</title>"));
    let feed = get(&app, "/c/mine/opds/new").await.text();
    assert!(feed.contains(r#"href="/c/mine/api/books/"#), "{feed}");
    assert!(feed.contains("urn:libkeeper:mine:book:"), "ids carry the collection");
    assert!(!feed.contains(r#"href="/api/"#));
    let os = get(&app, "/c/mine/opds/opensearch.xml").await.text();
    assert!(os.contains("/c/mine/opds/search?q={searchTerms}"), "{os}");

    // Health of a collection is public like /health.
    assert_eq!(get(&app, "/c/mine/health").await.json()["status"], "ok");
}

#[tokio::test]
async fn collections_from_config_file_and_repeated_db() {
    let a = fixture();
    let b = fixture();
    let dir = tempfile::tempdir().unwrap();
    let toml = dir.path().join("web.toml");
    std::fs::write(
        &toml,
        format!(
            "[[collections]]\ndb = {:?}\nname = \"Librusec\"\n\n[[collections]]\ndb = {:?}\nid = \"x\"\nlibrary_root = {:?}\n",
            a.db, b.db, b.lib
        ),
    )
    .unwrap();
    use clap::Parser;
    // LIBKEEPER_DB (e.g. the Docker image default) is ignored when the file has [[collections]].
    let cli = libkeeper_web::config::Cli::try_parse_from([
        "libkeeper-web",
        "--config",
        toml.to_str().unwrap(),
        "--db",
        "/nonexistent.sqlite",
        "--library-root",
        "/library",
    ])
    .unwrap();
    let c = libkeeper_web::Config::from_cli(cli).unwrap();
    assert_eq!(c.collection_list().len(), 2);
    let state = AppState::new(c).unwrap();
    let ids: Vec<&str> = state.collections.iter().map(|c| c.id.as_str()).collect();
    assert_eq!(ids, ["librusec", "x"]);
    assert_eq!(state.collections[1].name, "Test library", "name from the database");
    assert_eq!(state.collections[0].config.library_root, None, "a top-level library_root is not applied");
    assert_eq!(state.collections[1].config.library_root.as_deref(), Some(b.lib.as_path()));

    let cli = libkeeper_web::config::Cli::try_parse_from([
        "libkeeper-web",
        "--db",
        a.db.to_str().unwrap(),
        "--db",
        b.db.to_str().unwrap(),
    ])
    .unwrap();
    let c = libkeeper_web::Config::from_cli(cli).unwrap();
    let state = AppState::new(c).unwrap();
    assert_eq!(state.collections.len(), 2);
    assert_ne!(state.collections[0].id, state.collections[1].id, "duplicate names get distinct ids");
}

#[tokio::test]
async fn one_collection_keeps_unprefixed_links() {
    let f = fixture();
    let app = app(&f);
    let html = get(&app, "/").await.text();
    assert!(html.contains(r#"href="/book/"#));
    assert!(!html.contains("/c/"));
    assert!(!html.contains(r#"class="collections""#));
    let root = get(&app, "/opds").await.text();
    assert!(root.contains(r#"href="/opds/new""#), "single collection: the catalog root as before");
}

#[tokio::test]
async fn desktop_filters() {
    let mut f = fixture();
    let conn = writable(&f.db);
    let war = f.ids["war"];
    // Folder, keywords, Librusec rating, a recent added_date.
    let manual = insert(
        &conn,
        &B {
            title: "Field manual",
            authors: &["Ann Army"],
            genres: &["detective"],
            archive: "docs/manuals/field.fb2".into(),
            annotation: Some("Полевой УСТАВ"),
            lib_rate: Some(4),
            ..Default::default()
        },
    );
    let deeper = insert(
        &conn,
        &B { title: "Deep", authors: &["Ann Army"], archive: "docs/manuals/old/deep.fb2".into(), ..Default::default() },
    );
    let sibling = insert(
        &conn,
        &B { title: "Sibling", authors: &["Ann Army"], archive: "docs/manuals-2/s.fb2".into(), ..Default::default() },
    );
    conn.execute("UPDATE books SET keywords = 'Устав, служба' WHERE id = ?1", [manual]).unwrap();
    conn.execute("UPDATE books SET added_date = date('now', '-3 days') WHERE id = ?1", [deeper]).unwrap();
    drop(conn);
    f.ids.insert("manual", manual);
    let app = app(&f);
    let ids_of = |q: &'static str| {
        let app = app.clone();
        async move { all_ids(&app, q, 100).await }
    };

    // Annotation / keywords: Unicode case folding (ё/е, upper/lower), substring.
    assert_eq!(ids_of("annotation=устав").await, vec![manual]);
    assert_eq!(ids_of(&*Box::leak(format!("annotation={}", q("ЭПОПЕЯ")).into_boxed_str())).await, vec![war]);
    assert_eq!(ids_of(&*Box::leak(format!("keywords={}", q("служба")).into_boxed_str())).await, vec![manual]);

    // Folder: the folder and its sub-folders, not "docs/manuals-2".
    let mut got = ids_of("folder=docs/manuals").await;
    got.sort();
    assert_eq!(got, vec![manual, deeper]);
    assert_eq!(ids_of("folder=/docs/manuals/old/").await, vec![deeper]);
    assert!(ids_of("folder=docs/manuals-2").await.contains(&sibling));
    assert_eq!(get(&app, "/api/books?folder=../x").await.status, StatusCode::OK, "'..' is ignored, not an error");

    // Librusec rating, added in the last N days.
    assert_eq!(ids_of("lib_rate_min=4").await, vec![manual]);
    assert_eq!(ids_of("added_days=7").await, vec![deeper]);

    // Genre by translated name (the column holds codes): "Детектив" / "detective".
    let det = ids_of(&*Box::leak(format!("genre={}", q("детектив")).into_boxed_str())).await;
    assert!(det.contains(&manual), "{det:?}");
    assert!(!det.contains(&war));

    // "Opened in the app": no such column in this (older) database → nothing, no error.
    assert!(ids_of("read=opened").await.is_empty());
    let conn = writable(&f.db);
    conn.execute_batch("ALTER TABLE user_books ADD COLUMN opened_at TEXT; ALTER TABLE user_books ADD COLUMN open_count INTEGER NOT NULL DEFAULT 0;").unwrap();
    let key: String = conn.query_row("SELECT book_key FROM books WHERE id = ?1", [war], |r| r.get(0)).unwrap();
    conn.execute("INSERT INTO user_books (book_key, opened_at, updated_at) VALUES (?1, '2026-01-01', '2026-01-01')", [&key]).unwrap();
    drop(conn);
    assert_eq!(ids_of("read=opened").await, vec![war]);
    assert_eq!(get(&app, "/api/books?read=maybe").await.status, StatusCode::BAD_REQUEST);

    // The form shows the new fields; folders are listed with parents before children.
    let html = get(&app, "/").await.text();
    for name in ["annotation", "keywords", "added_days", "lib_rate_min", "folder", "genre"] {
        assert!(html.contains(&format!(r#"name="{name}""#)), "form field {name}");
    }
    let (p, c) = (html.find(r#"value="docs/manuals""#).unwrap(), html.find(r#"value="docs/manuals/old""#).unwrap());
    assert!(p < c && c < html.find(r#"value="docs/manuals-2""#).unwrap(), "folder order");
    assert!(!html.contains(r#"name="fulltext""#), "no full-text index → no field");
    assert!(!html.contains(r#"name="also_in""#), "one collection → no also-in filter");
}

/// `<db>.fulltext.sqlite` as the desktop app writes it (docs + FTS5 pages, rowid = doc << 20 | page).
fn write_fulltext_index(f: &Fixture, pages: &[(&str, &str)]) {
    let path = f.db.with_extension("").to_str().unwrap().to_owned() + ".fulltext.sqlite";
    let c = rusqlite::Connection::open(path).unwrap();
    c.execute_batch(
        "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);
         CREATE TABLE docs (id INTEGER PRIMARY KEY, book_key TEXT NOT NULL UNIQUE, format TEXT, archive_path TEXT,
           entry_path TEXT, title TEXT, file_size INTEGER, file_mtime INTEGER, entry_size INTEGER, status INTEGER NOT NULL,
           paged INTEGER NOT NULL DEFAULT 0, page_count INTEGER, text_pages INTEGER, chars INTEGER, method TEXT,
           indexed_at TEXT, error TEXT);
         CREATE VIRTUAL TABLE pages USING fts5(text, tokenize='unicode61 remove_diacritics 2');",
    )
    .unwrap();
    for (i, (key, text)) in pages.iter().enumerate() {
        let doc = i as i64 + 1;
        c.execute("INSERT INTO docs (id, book_key, status) VALUES (?1, ?2, 0)", rusqlite::params![doc, key]).unwrap();
        c.execute("INSERT INTO pages (rowid, text) VALUES (?1, ?2)", rusqlite::params![(doc << 20) | 3, text]).unwrap();
    }
}

#[tokio::test]
async fn full_text_index() {
    let f = fixture();
    let conn = writable(&f.db);
    let key = |id: i64| -> String { conn.query_row("SELECT book_key FROM books WHERE id = ?1", [id], |r| r.get(0)).unwrap() };
    let (war, sol) = (f.ids["war"], f.ids["solaris"]);
    write_fulltext_index(&f, &[(&key(war), "Всё смешалось в доме Облонских"), (&key(sol), "the ocean of Solaris thinks")]);
    drop(conn);
    let app = app(&f);
    assert_eq!(all_ids(&app, &format!("fulltext={}", q("смешал")), 50).await, vec![war], "prefix match");
    assert_eq!(all_ids(&app, &format!("fulltext={}", q("\"ocean of\"")), 50).await, vec![sol]);
    assert_eq!(all_ids(&app, &format!("fulltext={}", q("ocean -thinks")), 50).await, Vec::<i64>::new());
    assert_eq!(all_ids(&app, &format!("fulltext={}&q=war", q("смешалось")), 50).await, Vec::<i64>::new(), "combined with other filters");
    assert!(get(&app, "/").await.text().contains(r#"name="fulltext""#));
}

#[tokio::test]
async fn also_in_another_collection() {
    let a = fixture();
    let b = fixture();
    let own = add_own_book(&b);
    // Same work, different edition/file: title differs in tags and year, author written differently.
    let conn = writable(&a.db);
    let edition = insert(
        &conn,
        &B { title: "Only here [litres] 2001", authors: &["Writer, Solo"], archive: "x/only.pdf".into(), format: "pdf", ..Default::default() },
    );
    let unique_a = insert(&conn, &B { title: "Nowhere else", authors: &["Ann Other"], archive: "u.fb2".into(), ..Default::default() });
    drop(conn);
    let app = two_collections(&a, &b);

    let also = all_ids(&app, "also_in=1", 500).await;
    let only = all_ids(&app, "also_in=2", 500).await;
    assert!(also.contains(&edition), "matched across editions/authors written differently");
    assert!(only.contains(&unique_a) && !also.contains(&unique_a));
    assert!(also.contains(&a.ids["war"]), "fixture books exist in both");
    let all = all_ids(&app, "", 500).await;
    assert_eq!(also.len() + only.len(), all.len(), "the two states split the collection");

    let mine_only = all_ids(&app, "also_in=2", 500).await;
    assert!(!mine_only.is_empty());
    let r = get(&app, "/c/mine/api/books?also_in=1&limit=500").await;
    assert!(ids(&r.json()).contains(&own), "the other direction");
    assert!(get(&app, "/c/mine").await.text().contains(r#"name="also_in""#));
}
