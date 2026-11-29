mod common;

use std::io::Read;
use std::net::SocketAddr;

use axum::body::Body;
use axum::extract::ConnectInfo;
use axum::http::{header, Request, StatusCode};
use base64::Engine;
use common::*;
use libkeeper_web::query::{query_books_with_plan, BookParams, Cursor, Plan};
use libkeeper_web::{router, AppState};

// ---------- startup / schema ----------

#[tokio::test]
async fn refuses_unknown_schema_version() {
    let f = fixture_with(Opts { schema_version: "2", ..Default::default() });
    let err = AppState::new(config(&f)).err().expect("must refuse schemaVersion 2");
    assert!(err.to_string().contains("schemaVersion"), "{err}");
}

#[tokio::test]
async fn older_schemas_ask_to_open_in_desktop_app() {
    for v in ["3", "4"] {
        let f = fixture_with(Opts { schema_version: v, ..Default::default() });
        let err = AppState::new(config(&f)).err().expect("must refuse an older schemaVersion").to_string();
        assert!(err.contains(&format!("schemaVersion {v}")) && err.contains("desktop app"), "{err}");
        assert!(err.contains("needs 5") && err.contains("upgrades the schema"), "{err}");
    }
    for v in ["6", "x"] {
        let f = fixture_with(Opts { schema_version: v, ..Default::default() });
        let err = AppState::new(config(&f)).err().expect("must refuse an unknown schemaVersion").to_string();
        assert!(err.contains("unsupported libkeeper schemaVersion"), "{err}");
    }
    let f = fixture_with(Opts { schema_version: " 5 ", ..Default::default() });
    assert!(AppState::new(config(&f)).is_ok());
}

#[tokio::test]
async fn refuses_missing_db_and_never_creates_it() {
    let f = fixture();
    let mut c = config(&f);
    c.db = f.dir.path().join("nope.sqlite");
    assert!(AppState::new(c).is_err());
    assert!(!f.dir.path().join("nope.sqlite").exists());
}

#[tokio::test]
async fn refuses_public_bind_without_password() {
    let f = fixture();
    let mut c = config(&f);
    c.bind = "0.0.0.0:8080".parse().unwrap();
    assert!(AppState::new(c.clone()).is_err());
    c.password = Some("pw".into());
    assert!(AppState::new(c).is_ok());
}

#[tokio::test]
async fn connection_is_read_only() {
    let f = fixture();
    let state = AppState::new(config(&f)).unwrap();
    let r = state.pool.run(|c| Ok(c.execute("DELETE FROM settings", [])?)).await;
    assert!(r.is_err(), "writes must fail");
}

#[tokio::test]
async fn health_reports_book_count() {
    let f = fixture();
    let r = get(&app(&f), "/health").await;
    assert_eq!(r.status, StatusCode::OK);
    let v = r.json();
    assert_eq!(v["books"], 34);
    assert_eq!(v["schemaVersion"], 5);
}

// ---------- ordering + keyset pagination ----------

const SORTS: &[(&str, &str)] = &[
    ("title", "title_lc, author_lc"),
    ("author", "author_lc, title_lc"),
    ("genre", "genre_lc, author_lc, title_lc"),
    ("year", "year_of_publication, author_lc, title_lc"),
    ("added", "added_date, author_lc, title_lc"),
    ("language", "language_lc, author_lc, title_lc"),
    ("location", "archive_path, entry_path"),
];

fn reference_ids(f: &Fixture, cols: &str, desc: bool, where_: &str) -> Vec<i64> {
    let conn = writable(&f.db);
    let dir = if desc { " DESC" } else { "" };
    let order: Vec<String> = cols.split(", ").chain(["id"]).map(|c| format!("{c}{dir}")).collect();
    let sql = format!("SELECT id FROM books {where_} ORDER BY {}", order.join(", "));
    let mut stmt = conn.prepare(&sql).unwrap();
    stmt.query_map([], |r| r.get(0)).unwrap().map(Result::unwrap).collect()
}

#[tokio::test]
async fn keyset_pagination_matches_order_by_for_every_sort() {
    let f = fixture();
    let app = app(&f);
    for (sort, cols) in SORTS {
        for desc in [false, true] {
            let order = if desc { "desc" } else { "asc" };
            let expected = reference_ids(&f, cols, desc, "");
            for limit in [1, 3, 7, 200] {
                let got = all_ids(&app, &format!("sort={sort}&order={order}"), limit).await;
                assert_eq!(got, expected, "sort={sort} order={order} limit={limit}");
            }
        }
    }
}

#[tokio::test]
async fn pagination_with_filter_and_total() {
    let f = fixture();
    let app = app(&f);
    let expected = reference_ids(&f, "author_lc, title_lc", false, "WHERE series_lc = 'cycle'");
    assert_eq!(expected.len(), 25);
    assert_eq!(all_ids(&app, "series=cycle", 4).await, expected);
    let v = get(&app, "/api/books?series=CYCLE&limit=4&total=1").await.json();
    assert_eq!(v["total"], 25);
    assert_eq!(v["books"].as_array().unwrap().len(), 4);
}

#[tokio::test]
async fn bad_parameters_are_400() {
    let f = fixture();
    let app = app(&f);
    for uri in ["/api/books?sort=nope", "/api/books?order=up", "/api/books?after=garbage", "/api/books?year_from=abc", "/api/books?limit=0"] {
        assert_eq!(get(&app, uri).await.status, StatusCode::BAD_REQUEST, "{uri}");
    }
    // A cursor from a different sort is rejected.
    let v = get(&app, "/api/books?limit=1&sort=genre").await.json();
    let next = v["next"].as_str().unwrap();
    assert_eq!(get(&app, &format!("/api/books?sort=title&after={}", q(next))).await.status, StatusCode::BAD_REQUEST);
    // limit is capped at 200.
    let v = get(&app, "/api/books?limit=100000").await.json();
    assert_eq!(v["books"].as_array().unwrap().len(), 34);
}

// ---------- filters (FTS on and off must agree) ----------

async fn filter_ids(app: &axum::Router, query: &str) -> Vec<i64> {
    let mut v = all_ids(app, query, 200).await;
    v.sort();
    v
}

#[tokio::test]
async fn filters_fts_and_like_agree() {
    let with_fts = fixture();
    let without = fixture_with(Opts { fts_valid: false, ..Default::default() });
    let (a1, a2) = (app(&with_fts), app(&without));
    let id = |k: &str| with_fts.ids[k];
    let cases: Vec<(String, Vec<i64>)> = vec![
        (format!("title={}", q("мир")), vec![id("war")]),
        (format!("title={}", q("ЁЛКА")), vec![id("yolka")]),
        (format!("title={}", q("елка")), vec![id("yolka")]),
        (format!("author={}", q("ФЁДОР")), vec![id("yolka")]),
        (format!("author={}", q("LEM")), vec![id("solaris"), id("solaris_dup")]),
        (format!("author={}", q("ЛЕМ")), vec![]),
        (format!("author={}", q("Lem")), vec![id("solaris"), id("solaris_dup")]),
        (format!("author={}", q("stanisław")), vec![id("solaris"), id("solaris_dup")]),
        (format!("author={}&hide_dups=1", q("lem")), vec![id("solaris")]),
        (format!("q={}", q("толстой")), vec![id("war")]),
        (format!("q={}", q("эпопея")), vec![id("war")]),
        (format!("title={}", q("100%")), vec![id("pure")]),
        (format!("title={}", q("e_f")), vec![id("pure")]),
        (format!("title={}", q("%")), vec![id("pure")]),
        (format!("title={}", q("ми")), vec![id("war")]),
        (format!("genre={}", q("humor")), vec![id("pure")]),
        ("genre_code=sf_humor".into(), vec![id("pure")]),
        ("lang=PL".into(), vec![id("solaris"), id("solaris_dup")]),
        ("language=r".into(), vec![id("war"), id("yolka")]),
        ("year_from=1860&year_to=1870".into(), vec![id("war")]),
        ("year_to=1870".into(), vec![id("war")]),
        ("added_from=2023&added_to=2023".into(), vec![id("solaris_dup")]),
        (format!("series_exact={}", q("ЭПОПЕЯ")), vec![id("war")]),
        (format!("title={}", q("нет такой книги")), vec![]),
    ];
    let conn = rusqlite::Connection::open(&with_fts.db).unwrap();
    for (query, mut expected) in cases {
        expected.sort();
        assert_eq!(filter_ids(&a1, &query).await, expected, "fts: {query}");
        assert_eq!(filter_ids(&a2, &query).await, expected, "like: {query}");
        // Both query plans (index scan vs FTS/genre set) give identical pages, in order.
        for sort in ["author", "title", "year"] {
            let params: BookParams = serde_urlencoded::from_str(&format!("{query}&sort={sort}&limit=3")).unwrap();
            let mut page = params.to_page().unwrap();
            loop {
                let a = query_books_with_plan(&conn, &page, true, Plan::Scan).unwrap();
                let b = query_books_with_plan(&conn, &page, true, Plan::Set).unwrap();
                let ids = |p: &libkeeper_web::query::BookPage| p.books.iter().map(|b| b.id).collect::<Vec<_>>();
                assert_eq!(ids(&a), ids(&b), "plans differ: {query} sort={sort}");
                assert_eq!(a.next, b.next);
                match a.next {
                    Some(n) => page.after = Some(Cursor::decode(&n, page.sort).unwrap()),
                    None => break,
                }
            }
        }
    }
    // author_id via book_authors.
    let authors = get(&a1, &format!("/api/authors?prefix={}", q("jane"))).await.json();
    let jane = authors[0]["id"].as_i64().unwrap();
    assert_eq!(filter_ids(&a1, &format!("author_id={jane}")).await, vec![id("pure")]);
    // genre_code=sf (exact) does not match sf_humor.
    assert_eq!(filter_ids(&a1, "genre_code=sf").await.len(), 27);
}

// ---------- book details + downloads ----------

#[tokio::test]
async fn book_details() {
    let f = fixture();
    let app = app(&f);
    let v = get(&app, &format!("/api/books/{}", f.ids["pure"])).await.json();
    assert_eq!(v["title"], "100% Pure_Fun");
    assert_eq!(v["authors"][1]["name"], "Jane Roe");
    assert_eq!(v["genres"], serde_json::json!(["humor", "sf_humor"]));
    let v = get(&app, &format!("/api/books/{}", f.ids["solaris"])).await.json();
    assert_eq!(v["location"], "fb2-001000-001010.zip / 1006.zip / 1006.fb2");
    assert_eq!(get(&app, "/api/books/999999").await.status, StatusCode::NOT_FOUND);
}

#[tokio::test]
async fn downloads_are_byte_identical_including_nested_zip() {
    let f = fixture();
    let app = app(&f);
    assert_eq!(f.files.len(), 5);
    for (id, expected) in &f.files {
        let r = get(&app, &format!("/api/books/{id}/download")).await;
        assert_eq!(r.status, StatusCode::OK, "book {id}: {}", r.text());
        assert_eq!(&r.body, expected, "book {id}");
        assert_eq!(r.header("content-type").unwrap(), "application/x-fictionbook+xml");
        assert!(r.header("content-disposition").unwrap().contains("filename*=UTF-8''"));

        let r = get(&app, &format!("/api/books/{id}/download?format=zip")).await;
        assert_eq!(r.status, StatusCode::OK);
        let mut z = zip::ZipArchive::new(std::io::Cursor::new(r.body)).unwrap();
        assert_eq!(z.len(), 1);
        let mut data = Vec::new();
        z.by_index(0).unwrap().read_to_end(&mut data).unwrap();
        assert_eq!(&data, expected);
    }
    let r = get(&app, &format!("/api/books/{}/download", f.ids["solaris"])).await;
    assert!(r.header("content-disposition").unwrap().contains("Solaris"));
    assert_eq!(get(&app, &format!("/api/books/{}/download", f.ids["anon"])).await.status, StatusCode::NOT_FOUND);
    assert_eq!(get(&app, "/api/books/424242/download").await.status, StatusCode::NOT_FOUND);
    assert_eq!(
        get(&app, &format!("/api/books/{}/download?format=exe", f.ids["war"])).await.status,
        StatusCode::BAD_REQUEST
    );
}

#[tokio::test]
async fn path_traversal_is_rejected() {
    let f = fixture();
    let app = app(&f);
    for key in ["evil", "traversal", "symlink"] {
        for fmt in ["", "?format=zip"] {
            let r = get(&app, &format!("/api/books/{}/download{fmt}", f.ids[key])).await;
            assert_eq!(r.status, StatusCode::FORBIDDEN, "{key}: {}", r.text());
            assert!(!r.text().contains("evil"), "no file content leaks");
        }
    }
    // Library root missing from settings => nothing can be downloaded.
    let conn = writable(&f.db);
    conn.execute("DELETE FROM settings WHERE key = 'absoluteLibraryPath'", []).unwrap();
    drop(conn);
    let r = get(&app, &format!("/api/books/{}/download", f.ids["war"])).await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
}

#[tokio::test]
async fn library_root_override_maps_paths() {
    let f = fixture();
    let mount = f.dir.path().join("mnt");
    std::fs::create_dir(&mount).unwrap();
    // Move the library to another place; absoluteLibraryPath still has the old location.
    let moved = mount.join("books");
    std::fs::rename(&f.lib, &moved).unwrap();
    let mut c = config(&f);
    c.library_root = Some(moved);
    let app = router(AppState::new(c).unwrap());
    let (id, expected) = &f.files[2];
    let r = get(&app, &format!("/api/books/{id}/download")).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    assert_eq!(&r.body, expected);
    // Paths outside absoluteLibraryPath are still rejected.
    let r = get(&app, &format!("/api/books/{}/download", f.ids["evil"])).await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
}

#[tokio::test]
async fn download_selected_as_zip() {
    let f = fixture();
    let app = app(&f);
    let body = format!("ids={}&ids={}&ids={}", f.ids["war"], f.ids["solaris"], f.ids["anon"]);
    let req = Request::post("/api/download")
        .header(header::CONTENT_TYPE, "application/x-www-form-urlencoded")
        .body(Body::from(body))
        .unwrap();
    let r = send(&app, req).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    let mut z = zip::ZipArchive::new(std::io::Cursor::new(r.body)).unwrap();
    let names: Vec<String> = (0..z.len()).map(|i| z.by_index(i).unwrap().name().to_owned()).collect();
    assert_eq!(names, vec!["Лев Толстой - Война и мир.fb2", "Stanisław Lem - Solaris.fb2", "errors.txt"]);
    let mut data = Vec::new();
    z.by_name("Stanisław Lem - Solaris.fb2").unwrap().read_to_end(&mut data).unwrap();
    assert_eq!(data, f.files.iter().find(|(id, _)| *id == f.ids["solaris"]).unwrap().1);

    let req = Request::post("/api/download").body(Body::from("")).unwrap();
    assert_eq!(send(&app, req).await.status, StatusCode::BAD_REQUEST);
    let many: Vec<String> = (1..=101).map(|i| format!("ids={i}")).collect();
    let req = Request::post("/api/download").body(Body::from(many.join("&"))).unwrap();
    assert_eq!(send(&app, req).await.status, StatusCode::BAD_REQUEST);
}

// ---------- facets ----------

#[tokio::test]
async fn facets() {
    let f = fixture();
    let app = app(&f);
    let g = get(&app, "/api/genres").await.json();
    let sf = g.as_array().unwrap().iter().find(|c| c["code"] == "sf").unwrap();
    assert_eq!(sf["count"], 27);
    let l = get(&app, "/api/languages").await.json();
    assert_eq!(l[0]["value"], "en");
    assert!(l.as_array().unwrap().iter().any(|c| c["value"] == "pl" && c["count"] == 2));
    let a = get(&app, &format!("/api/authors?prefix={}", q("ФЁ"))).await.json();
    assert_eq!(a.as_array().unwrap().len(), 1);
    assert_eq!(a[0]["name"], "Фёдор Достоевский");
    assert_eq!(a[0]["books"], 1);
    let a = get(&app, "/api/authors?prefix=").await.json();
    assert_eq!(a.as_array().unwrap().len(), 8);
    let s = get(&app, "/api/series?prefix=c").await.json();
    assert_eq!(s[0]["name"], "Cycle");
    assert_eq!(s[0]["books"], 25);
}

// ---------- OPDS ----------

/// Parse an Atom document; check well-formedness and required Atom elements.
fn check_atom(xml: &str) -> (Vec<String>, Vec<(String, String)>) {
    use quick_xml::events::Event;
    let mut reader = quick_xml::Reader::from_str(xml);
    let mut stack: Vec<String> = Vec::new();
    let mut entry_children: Vec<String> = Vec::new();
    let mut entries = 0;
    let mut feed_children = Vec::new();
    let mut links = Vec::new();
    let mut titles = Vec::new();
    let mut text_target: Option<String> = None;
    loop {
        match reader.read_event().unwrap_or_else(|e| panic!("malformed XML: {e}\n{xml}")) {
            Event::Start(e) | Event::Empty(e) if false => drop(e),
            Event::Start(e) => {
                let name = String::from_utf8(e.name().as_ref().to_vec()).unwrap();
                if stack.len() == 1 {
                    feed_children.push(name.clone());
                }
                if stack.last().map(String::as_str) == Some("entry") {
                    entry_children.push(name.clone());
                }
                if name == "entry" {
                    entry_children.clear();
                }
                if name == "title" && stack.last().map(String::as_str) == Some("entry") {
                    text_target = Some(String::new());
                }
                stack.push(name);
            }
            Event::Empty(e) => {
                let name = String::from_utf8(e.name().as_ref().to_vec()).unwrap();
                if stack.last().map(String::as_str) == Some("entry") {
                    entry_children.push(name.clone());
                }
                if stack.len() == 1 {
                    feed_children.push(name.clone());
                }
                if name == "link" {
                    let mut rel = String::new();
                    let mut href = String::new();
                    for a in e.attributes() {
                        let a = a.unwrap();
                        let v = a.unescape_value().unwrap().into_owned();
                        match a.key.as_ref() {
                            b"rel" => rel = v,
                            b"href" => href = v,
                            _ => {}
                        }
                    }
                    links.push((rel, href));
                }
            }
            Event::Text(t) => {
                if let Some(s) = text_target.as_mut() {
                    s.push_str(&t.decode().unwrap());
                }
            }
            Event::GeneralRef(r) => {
                if let Some(s) = text_target.as_mut() {
                    let name = String::from_utf8(r.to_vec()).unwrap();
                    s.push_str(match name.as_str() { "amp" => "&", "lt" => "<", "gt" => ">", "quot" => "\"", _ => "'" });
                }
            }
            Event::End(_) => {
                let name = stack.pop().unwrap();
                if name == "title" {
                    if let Some(t) = text_target.take() {
                        titles.push(t);
                    }
                }
                if name == "entry" {
                    entries += 1;
                    for req in ["id", "title", "updated"] {
                        assert!(entry_children.iter().any(|c| c == req), "entry without <{req}>: {xml}");
                    }
                    let alt = links.iter().any(|(r, _)| r == "alternate");
                    assert!(entry_children.iter().any(|c| c == "content") || alt, "entry without content/alternate");
                }
            }
            Event::Eof => break,
            _ => {}
        }
    }
    assert!(stack.is_empty());
    for req in ["id", "title", "updated", "author"] {
        assert!(feed_children.iter().any(|c| c == req), "feed without <{req}>");
    }
    let _ = entries;
    (titles, links)
}

#[tokio::test]
async fn opds_catalog() {
    let f = fixture();
    let app = app(&f);

    let r = get(&app, "/opds").await;
    assert_eq!(r.status, StatusCode::OK);
    assert!(r.header("content-type").unwrap().starts_with("application/atom+xml;profile=opds-catalog;kind=navigation"));
    let (titles, links) = check_atom(&r.text());
    assert_eq!(titles.len(), 5);
    for href in ["/opds/new", "/opds/authors", "/opds/genres", "/opds/series", "/opds/groups", "/opds/opensearch.xml"] {
        assert!(links.iter().any(|(_, h)| h == href), "missing link {href}");
    }

    let r = get(&app, "/opds/opensearch.xml").await;
    assert!(r.text().contains("/opds/search?q={searchTerms}"));
    assert!(r.text().contains("http://localhost/opds/search"));

    // Search: Cyrillic, folded; duplicates hidden.
    let r = get(&app, &format!("/opds/search?q={}", q("ЁЛКА"))).await;
    assert!(r.header("content-type").unwrap().contains("kind=acquisition"));
    let (titles, links) = check_atom(&r.text());
    assert_eq!(titles, vec!["Ёлка у Христа"]);
    let dl = format!("/api/books/{}/download", f.ids["yolka"]);
    assert!(links.iter().any(|(rel, h)| rel == "http://opds-spec.org/acquisition/open-access" && *h == dl));
    let (titles, _) = check_atom(&get(&app, "/opds/search?q=solaris").await.text());
    assert_eq!(titles.len(), 1, "duplicate hidden");

    // New arrivals: added_date desc, id desc, paginated with rel=next (50 per page; 34 books ->
    // one page). Newest visible date is 2022 (the 2023 copy is a hidden duplicate).
    let (titles, links) = check_atom(&get(&app, "/opds/new").await.text());
    assert_eq!(titles.len(), 33);
    assert!(!links.iter().any(|(r, _)| r == "next"));
    assert!(titles[0].starts_with("Cycle book 23"), "{titles:?}");

    // Genres → genre feed with next-page link.
    let (titles, links) = check_atom(&get(&app, "/opds/genres").await.text());
    assert!(titles.contains(&"Science fiction".to_string()), "{titles:?}");
    assert!(links.iter().any(|(_, h)| h == "/opds/genre/sf"));
    let r = get(&app, "/opds/genre/sf_humor").await;
    let (titles, _) = check_atom(&r.text());
    assert_eq!(titles, vec!["100% Pure_Fun"]);
    assert!(r.text().contains("<title>Humorous science fiction</title>") || r.text().contains("label=\"Humorous"), "{}", r.text());

    // Authors navigation → author feed.
    let (titles, links) = check_atom(&get(&app, "/opds/authors").await.text());
    assert!(titles.contains(&"Лев Толстой".to_string()), "{titles:?}");
    let (_, href) = links.iter().find(|(_, h)| h.starts_with("/opds/author/")).unwrap().clone();
    let r = get(&app, &href).await;
    assert_eq!(r.status, StatusCode::OK);
    check_atom(&r.text());
    assert_eq!(get(&app, "/opds/author/99999").await.status, StatusCode::NOT_FOUND);

    // Series navigation → series feed ordered by series_number.
    let (titles, _) = check_atom(&get(&app, "/opds/series").await.text());
    assert!(titles.contains(&"Cycle".to_string()));
    let (titles, _) = check_atom(&get(&app, "/opds/series/books?name=Cycle").await.text());
    assert_eq!(titles.len(), 25);
    assert!(titles[0].contains("#1)"), "{}", titles[0]);
    assert!(titles[24].contains("#25)"));
}

#[tokio::test]
async fn opds_pagination_next_link() {
    let f = fixture();
    let app = app(&f);
    // genre sf has 27 books (26 visible with duplicates hidden): fits one page of 50.
    let (titles, links) = check_atom(&get(&app, "/opds/genre/sf").await.text());
    assert_eq!(titles.len(), 26);
    assert!(!links.iter().any(|(r, _)| r == "next"));
    // Force pagination through the JSON-compatible cursor used by OPDS.
    let page1 = get(&app, "/api/books?sort=new&order=desc&hide_dups=1&limit=10").await.json();
    let next = page1["next"].as_str().unwrap();
    let (titles, links) = check_atom(&get(&app, &format!("/opds/new?after={}", q(next))).await.text());
    assert_eq!(titles.len(), 23);
    assert!(links.iter().any(|(r, h)| r == "self" && h.contains("after=")));
}

// ---------- auth + security ----------

fn with_password(f: &Fixture) -> axum::Router {
    let mut c = config(f);
    c.password = Some("s3cret".into());
    router(AppState::new(c).unwrap())
}

fn basic(pw: &str) -> String {
    format!("Basic {}", base64::engine::general_purpose::STANDARD.encode(format!("reader:{pw}")))
}

#[tokio::test]
async fn auth_basic_and_cookie() {
    let f = fixture();
    let app = with_password(&f);

    assert_eq!(get(&app, "/health").await.status, StatusCode::OK);
    assert_eq!(get(&app, "/static/app.css").await.status, StatusCode::OK);
    let r = get(&app, "/api/books").await;
    assert_eq!(r.status, StatusCode::UNAUTHORIZED);
    assert!(r.header("www-authenticate").unwrap().starts_with("Basic"));
    assert_eq!(get(&app, "/opds").await.status, StatusCode::UNAUTHORIZED);
    assert_eq!(get(&app, &format!("/api/books/{}/download", f.ids["war"])).await.status, StatusCode::UNAUTHORIZED);

    let req = |pw: &str| Request::get("/opds").header(header::AUTHORIZATION, basic(pw)).body(Body::empty()).unwrap();
    assert_eq!(send(&app, req("s3cret")).await.status, StatusCode::OK);
    assert_eq!(send(&app, req("wrong")).await.status, StatusCode::UNAUTHORIZED);

    // The login page shows the password form and nothing about the library.
    let page = get(&app, "/login").await;
    assert_eq!(page.status, StatusCode::OK);
    let html = page.text();
    assert!(html.contains(r#"name="password""#));
    for leak in ["/opds", "/groups", "/lang/", "brand", "collections", "<script", "LibKeeper"] {
        assert!(!html.contains(leak), "login page shows {leak}: {html}");
    }

    // Browser: redirect to the login form, log in, use the cookie.
    let r = send(&app, Request::get("/?q=x").header(header::ACCEPT, "text/html").body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::SEE_OTHER);
    assert!(r.header("location").unwrap().starts_with("/login?next="));
    let login = |pw: &str| {
        Request::post("/login")
            .header(header::CONTENT_TYPE, "application/x-www-form-urlencoded")
            .body(Body::from(format!("password={pw}&next=%2F%3Fq%3Dx")))
            .unwrap()
    };
    let r = send(&app, login("bad")).await;
    assert_eq!(r.status, StatusCode::UNAUTHORIZED);
    assert!(r.header("set-cookie").is_none());
    let r = send(&app, login("s3cret")).await;
    assert_eq!(r.status, StatusCode::SEE_OTHER);
    assert_eq!(r.header("location").unwrap(), "/?q=x");
    let cookie = r.header("set-cookie").unwrap();
    assert!(cookie.contains("HttpOnly") && cookie.contains("SameSite=Strict"));
    let cookie = cookie.split(';').next().unwrap().to_owned();
    let r = send(&app, Request::get("/api/books").header(header::COOKIE, &cookie).body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::OK);
    // Logout invalidates the session.
    let r = send(&app, Request::post("/logout").header(header::COOKIE, &cookie).body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::SEE_OTHER);
    let r = send(&app, Request::get("/api/books").header(header::COOKIE, &cookie).body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::UNAUTHORIZED);
    // Open redirect is not possible.
    let r = send(
        &app,
        Request::post("/login")
            .header(header::CONTENT_TYPE, "application/x-www-form-urlencoded")
            .body(Body::from("password=s3cret&next=%2F%2Fevil.example"))
            .unwrap(),
    )
    .await;
    assert_eq!(r.header("location").unwrap(), "/");
}

#[tokio::test]
async fn failed_logins_are_rate_limited() {
    let f = fixture();
    let app = with_password(&f);
    let ip: SocketAddr = "10.1.2.3:5555".parse().unwrap();
    let req = |pw: &str| {
        let mut r = Request::get("/api/books").header(header::AUTHORIZATION, basic(pw)).body(Body::empty()).unwrap();
        r.extensions_mut().insert(ConnectInfo(ip));
        r
    };
    for _ in 0..10 {
        assert_eq!(send(&app, req("wrong")).await.status, StatusCode::UNAUTHORIZED);
    }
    // Locked out even with the right password, so guessing reveals nothing.
    assert_eq!(send(&app, req("s3cret")).await.status, StatusCode::TOO_MANY_REQUESTS);
    // Another client is unaffected.
    let mut r = Request::get("/api/books").header(header::AUTHORIZATION, basic("s3cret")).body(Body::empty()).unwrap();
    r.extensions_mut().insert(ConnectInfo("10.9.9.9:1".parse::<SocketAddr>().unwrap()));
    assert_eq!(send(&app, r).await.status, StatusCode::OK);
}

#[tokio::test]
async fn security_headers_and_csrf() {
    let f = fixture();
    let app = app(&f);
    let r = get(&app, "/").await;
    assert_eq!(r.status, StatusCode::OK);
    assert_eq!(r.header("x-content-type-options").unwrap(), "nosniff");
    assert_eq!(r.header("x-frame-options").unwrap(), "DENY");
    assert!(r.header("content-security-policy").unwrap().contains("default-src 'self'"));
    let r = get(&app, "/static/../Cargo.toml").await;
    assert_ne!(r.status, StatusCode::OK);
    assert_eq!(get(&app, "/static/").await.status, StatusCode::NOT_FOUND);
    let r = send(
        &app,
        Request::post("/api/download")
            .header(header::ORIGIN, "http://evil.example")
            .header(header::HOST, "127.0.0.1:8080")
            .body(Body::from("ids=1"))
            .unwrap(),
    )
    .await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
    let r = send(&app, Request::post("/update").header("sec-fetch-site", "cross-site").body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
}

// ---------- HTML UI ----------

#[tokio::test]
async fn html_ui() {
    let f = fixture();
    let app = app(&f);
    let r = get(&app, "/").await;
    let html = r.text();
    assert!(html.contains("Test library"));
    assert!(html.contains("hx-get=\"/count?\""), "lazy count");
    assert_eq!(get(&app, "/count").await.text(), "<p class=\"count\">Books in view: 34</p>");
    assert!(get(&app, "/count?author=lem&hide_dups=1").await.text().contains("Books in view: 1"));
    assert!(!html.contains("hx-trigger=\"revealed\""), "all 34 rows fit on the first page");
    let html = get(&app, "/?limit=10").await.text();
    assert!(html.contains("hx-trigger=\"revealed\""), "infinite scroll sentinel");
    assert!(html.contains("/static/htmx-2.0.4.min.js"));

    // htmx live filter returns only the results fragment.
    let r = send(
        &app,
        Request::get(format!("/?title={}", q("мир")))
            .header("hx-request", "true")
            .header("hx-target", "results")
            .body(Body::empty())
            .unwrap(),
    )
    .await;
    let frag = r.text();
    assert!(!frag.contains("<html"));
    assert!(frag.contains("Война и мир") && !frag.contains("Solaris"));

    // Infinite scroll rows.
    let v = get(&app, "/api/books?limit=50").await.json();
    assert!(v["next"].is_null());
    let r = get(&app, "/rows?limit=5").await;
    assert!(r.text().starts_with("<tr>"));
    assert!(r.text().contains("/rows?") && r.text().contains("after="));

    // Russian UI via cookie and Belarusian via Accept-Language.
    let r = send(&app, Request::get("/count").header(header::COOKIE, "ui_lang=ru").body(Body::empty()).unwrap()).await;
    assert!(r.text().contains("Книг в списке: 34"));
    let r = send(&app, Request::get("/").header(header::COOKIE, "ui_lang=ru").body(Body::empty()).unwrap()).await;
    assert!(r.text().contains("Фильтр по названию"));
    let r = send(&app, Request::get("/count").header("accept-language", "be-BY,be;q=0.9").body(Body::empty()).unwrap()).await;
    assert!(r.text().contains("Кніг у спісе: 34"));
    let r = get(&app, "/lang/be?next=%2Fbook%2F1").await;
    assert_eq!(r.header("location").unwrap(), "/book/1");
    assert!(r.header("set-cookie").unwrap().starts_with("ui_lang=be"));

    // Book page escapes content and links downloads.
    let r = get(&app, &format!("/book/{}", f.ids["war"])).await;
    let html = r.text();
    assert!(html.contains("Роман-эпопея."));
    assert!(html.contains(&format!("/api/books/{}/download?format=zip", f.ids["war"])));
    assert_eq!(get(&app, "/book/987654").await.status, StatusCode::NOT_FOUND);
}

// ---------- W10: update via desktop CLI ----------

fn fake_cli(f: &Fixture, body: &str) -> std::path::PathBuf {
    use std::os::unix::fs::PermissionsExt;
    let p = f.dir.path().join("fake-libkeeper");
    std::fs::write(&p, format!("#!/bin/sh\n{body}\n")).unwrap();
    std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o755)).unwrap();
    p
}

async fn wait_done(app: &axum::Router, auth: &str) -> serde_json::Value {
    for _ in 0..200 {
        let r = send(app, Request::get("/api/update").header(header::AUTHORIZATION, auth).body(Body::empty()).unwrap()).await;
        let v = r.json();
        if v["phase"] != "running" {
            return v;
        }
        tokio::time::sleep(std::time::Duration::from_millis(25)).await;
    }
    panic!("update did not finish");
}

#[tokio::test]
async fn update_runs_cli_and_reports_progress() {
    let f = fixture();
    let args_file = f.dir.path().join("args.txt");
    let bin = fake_cli(
        &f,
        &format!(
            "echo \"$@\" > '{}'\necho 'PROGRESS 1 3'\nsleep 0.3\necho 'WARNING broken.zip: bad crc' >&2\n\
             echo 'PROGRESS 3 3'\necho 'DONE books=12 files=3 removed=1 warnings=1'\nexit 0",
            args_file.display()
        ),
    );
    let mut c = config(&f);
    c.password = Some("pw".into());
    c.libkeeper_bin = Some(bin);
    let app = router(AppState::new(c).unwrap());
    let auth = basic("pw");

    // Auth required.
    assert_eq!(send(&app, Request::post("/api/update").body(Body::empty()).unwrap()).await.status, StatusCode::UNAUTHORIZED);

    let start = || {
        Request::post("/api/update")
            .header(header::AUTHORIZATION, &auth)
            .header(header::CONTENT_TYPE, "application/x-www-form-urlencoded")
            .body(Body::from("remove_missing=1"))
            .unwrap()
    };
    let r = send(&app, start()).await;
    assert_eq!(r.status, StatusCode::ACCEPTED, "{}", r.text());
    // Only one run at a time.
    assert_eq!(send(&app, start()).await.status, StatusCode::CONFLICT);

    let v = wait_done(&app, &auth).await;
    assert_eq!(v["phase"], "done", "{v}");
    assert_eq!(v["processed"], 3);
    assert_eq!(v["total"], 3);
    assert_eq!(v["done"]["books"], 12);
    assert_eq!(v["done"]["removed"], 1);
    assert_eq!(v["warnings"][0], "broken.zip: bad crc");
    let args = std::fs::read_to_string(&args_file).unwrap();
    assert_eq!(args.trim(), format!("--update {} --remove-missing", f.db.display()));

    // HTML fragment shows the localized summary; a new run is allowed after completion.
    let r = send(&app, Request::get("/update/status").header(header::AUTHORIZATION, &auth).header(header::COOKIE, "ui_lang=ru").body(Body::empty()).unwrap()).await;
    assert!(r.text().contains("База обновлена: 12 книг из 3 файлов"), "{}", r.text());
    assert_eq!(send(&app, start()).await.status, StatusCode::ACCEPTED);
    wait_done(&app, &auth).await;
}

#[tokio::test]
async fn update_failure_and_disabled() {
    let f = fixture();
    let bin = fake_cli(&f, "echo 'error: cannot open db' >&2\nexit 3");
    let mut c = config(&f);
    c.password = Some("pw".into());
    c.libkeeper_bin = Some(bin.clone());
    let app = router(AppState::new(c).unwrap());
    let auth = basic("pw");
    let r = send(&app, Request::post("/api/update").header(header::AUTHORIZATION, &auth).body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::ACCEPTED);
    let v = wait_done(&app, &auth).await;
    assert_eq!(v["phase"], "failed");
    assert_eq!(v["exit_code"], 3);
    assert_eq!(v["messages"][0], "error: cannot open db");

    // Without a password the update action is disabled even if the binary is configured.
    let mut c = config(&f);
    c.libkeeper_bin = Some(bin);
    let app = router(AppState::new(c).unwrap());
    let r = send(&app, Request::post("/api/update").body(Body::empty()).unwrap()).await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
}

// ---------- genre names (docs/genres.json) ----------

#[tokio::test]
async fn genre_names_are_translated() {
    let f = fixture();
    let app = app(&f);
    let ru = |uri: &str| Request::get(uri).header(header::COOKIE, "ui_lang=ru").body(Body::empty()).unwrap();

    // API: name for the requested language, code kept; unknown/free-text unchanged.
    let g = get(&app, "/api/genres?lang=ru").await.json();
    let find = |code: &str| g.as_array().unwrap().iter().find(|c| c["code"] == code).cloned().unwrap();
    assert_eq!(find("sf")["name"], "Научная фантастика");
    assert_eq!(find("sf")["category"], "Фантастика и фэнтези");
    assert_eq!(find("sf")["count"], 27);
    assert_eq!(find("Русская классика")["name"], "Русская классика");
    assert!(find("Русская классика")["category"].is_null());
    let g = send(&app, Request::get("/api/genres").header("accept-language", "be").body(Body::empty()).unwrap()).await.json();
    assert!(g.as_array().unwrap().iter().any(|c| c["code"] == "sf" && c["name"] == "Навуковая фантастыка"));

    // HTML: grouped drop-down, genre column, book page.
    let html = send(&app, ru("/")).await.text();
    assert!(html.contains("<optgroup label=\"Фантастика и фэнтези\">"), "optgroup");
    assert!(html.contains("<option value=\"sf\">Научная фантастика (27)</option>"));
    assert!(html.contains("<optgroup label=\"Другое\"><option value=\"Русская классика\">Русская классика (1)</option>"));
    assert!(html.contains(">Юмор: прочее, Юмористическая фантастика<"), "genre column");
    let html = send(&app, ru(&format!("/book/{}", f.ids["yolka"]))).await.text();
    assert!(html.contains("title=\"prose_rus_classic\">Русская классическая проза</a>"));
    let html = get(&app, &format!("/book/{}", f.ids["anon"])).await.text();
    assert!(html.contains(">Русская классика</a>"));

    // OPDS: genre list, genre feed title, entry categories.
    let opds = send(&app, ru("/opds/genres")).await.text();
    assert!(opds.contains("<title>Научная фантастика</title>"));
    assert!(opds.contains("Фантастика и фэнтези · Книг: 27"));
    let opds = send(&app, ru("/opds/genre/sf_humor")).await.text();
    assert!(opds.contains("<title>Юмористическая фантастика</title>"));
    assert!(opds.contains("term=\"sf_humor\" label=\"Юмористическая фантастика\""));
    let opds = get(&app, &format!("/opds/genre/{}", q("Русская классика"))).await.text();
    assert!(opds.contains("<title>Русская классика</title>"));
}
