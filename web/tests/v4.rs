//! Schema v4 features: search everything, EPUB, covers, added_date, Librusec data, user data.
mod common;

use axum::body::Body;
use axum::http::{header, Request, StatusCode};
use common::*;
use libkeeper_web::query::{query_books_with_plan, BookParams, Cursor, Plan};

fn setup(fts_valid: bool) -> (Fixture, std::collections::HashMap<&'static str, i64>, axum::Router) {
    let mut f = fixture_with(Opts { fts_valid, ..Default::default() });
    let ids = add_v4_books(&mut f);
    let app = app(&f);
    (f, ids, app)
}

async fn sorted_ids(app: &axum::Router, query: &str) -> Vec<i64> {
    let mut v = all_ids(app, query, 200).await;
    v.sort();
    v
}

/// Reference: every word of searchKey(q) is a substring of title_lc, author_lc or series_lc.
fn reference_q(f: &Fixture, q: &str) -> Vec<i64> {
    let conn = writable(&f.db);
    let words: Vec<String> = libkeeper_web::search_key::search_key(q).split_whitespace().map(str::to_owned).collect();
    let mut stmt = conn.prepare("SELECT id, coalesce(title_lc,''), coalesce(author_lc,''), coalesce(series_lc,'') FROM books ORDER BY id").unwrap();
    stmt.query_map([], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?, r.get::<_, String>(2)?, r.get::<_, String>(3)?)))
        .unwrap()
        .map(Result::unwrap)
        .filter(|(_, t, a, s)| words.iter().all(|w| t.contains(w.as_str()) || a.contains(w.as_str()) || s.contains(w.as_str())))
        .map(|(id, ..)| id)
        .collect()
}

#[tokio::test]
async fn search_everything_words_and() {
    for fts in [true, false] {
        let (f, ids, app) = setup(fts);
        let onegin = ids["onegin"];
        let cases: &[(&str, Option<Vec<i64>>)] = &[
            ("пуш евг", Some(vec![onegin])),           // words hit author and title
            ("ЕВГ   Пушкин", Some(vec![onegin])),      // folding, extra whitespace
            ("он пуш", Some(vec![onegin])),            // 2-letter word via LIKE + FTS word
            ("он", None),                              // only a short word
            ("пуш xyz", Some(vec![])),                 // every word must match
            ("LEM solaris", Some(vec![f.ids["solaris"], f.ids["solaris_dup"]])),
            ("cycle ann", None),                       // series + author
            ("ёлка", Some(vec![f.ids["yolka"]])),
            ("100% pure_", Some(vec![f.ids["pure"]])), // LIKE metacharacters are literal
            ("\"мир", Some(vec![])),                   // quote is escaped in the FTS query
            ("эпопея толстой мир", Some(vec![f.ids["war"]])),
        ];
        let conn = rusqlite::Connection::open(&f.db).unwrap();
        for (q, expected) in cases {
            let expected = expected.clone().unwrap_or_else(|| reference_q(&f, q));
            assert_eq!(expected, reference_q(&f, q), "reference for {q:?}");
            assert_eq!(sorted_ids(&app, &format!("q={}", q_enc(q))).await, expected, "fts={fts} q={q:?}");
            // Index-scan and FTS-set plans agree page by page.
            let params: BookParams = serde_urlencoded::from_str(&format!("q={}&limit=2", q_enc(q))).unwrap();
            let mut page = params.to_page().unwrap();
            loop {
                let a = query_books_with_plan(&conn, &page, fts, Plan::Scan).unwrap();
                let b = query_books_with_plan(&conn, &page, fts, Plan::Set).unwrap();
                let ids = |p: &libkeeper_web::query::BookPage| p.books.iter().map(|b| b.id).collect::<Vec<_>>();
                assert_eq!(ids(&a), ids(&b), "plans differ: {q}");
                match a.next {
                    Some(n) => page.after = Some(Cursor::decode(&n, page.sort).unwrap()),
                    None => break,
                }
            }
        }
        assert!(!reference_q(&f, "он").is_empty());
        // HTML count and OPDS search use the same semantics.
        assert!(get(&app, &format!("/count?q={}", q_enc("пуш евг"))).await.text().contains("Books in view: 1"));
        let opds = get(&app, &format!("/opds/search?q={}", q_enc("он пуш"))).await.text();
        assert!(opds.contains("<title>Евгений Онегин</title>"), "{opds}");
    }
}

fn q_enc(s: &str) -> String {
    q(s)
}

#[tokio::test]
async fn epub_download_and_links() {
    let (f, ids, app) = setup(true);
    for key in ["epub3", "epub2", "epub_nocover"] {
        let id = ids[key];
        let expected = &f.files.iter().find(|(i, _)| *i == id).unwrap().1;
        let r = get(&app, &format!("/api/books/{id}/download")).await;
        assert_eq!(r.status, StatusCode::OK, "{key}: {}", r.text());
        assert_eq!(&r.body, expected, "{key} byte-identical");
        assert_eq!(r.header("content-type").unwrap(), "application/epub+zip");
        let cd = r.header("content-disposition").unwrap();
        assert!(cd.contains(&format!("filename=\"{id}.epub\"")) && cd.contains(".epub"), "{cd}");
        assert_eq!(get(&app, &format!("/api/books/{id}/download?format=epub")).await.status, StatusCode::OK);
        // No .fb2.zip / .fb2 for EPUB.
        for fmt in ["zip", "fb2", "fb2.zip"] {
            assert_eq!(get(&app, &format!("/api/books/{id}/download?format={fmt}")).await.status, StatusCode::BAD_REQUEST);
        }
    }
    assert_eq!(
        get(&app, &format!("/api/books/{}/download?format=epub", f.ids["war"])).await.status,
        StatusCode::BAD_REQUEST
    );
    let v = get(&app, &format!("/api/books/{}", ids["epub3"])).await.json();
    assert_eq!(v["format"], "epub");
    assert_eq!(v["location"], "plain/book.epub");
    let v = get(&app, &format!("/api/books/{}", ids["epub2"])).await.json();
    assert_eq!(v["location"], "epubs.zip / inner.zip / old.epub");

    // Selected download names each file with its own extension.
    let req = Request::post("/api/download")
        .header(header::CONTENT_TYPE, "application/x-www-form-urlencoded")
        .body(Body::from(format!("ids={}&ids={}", ids["epub3"], f.ids["war"])))
        .unwrap();
    let r = send(&app, req).await;
    let z = zip::ZipArchive::new(std::io::Cursor::new(r.body)).unwrap();
    let names: Vec<&str> = z.file_names().collect();
    assert!(names.contains(&"E. Author - Epub three.epub") && names.contains(&"Лев Толстой - Война и мир.fb2"), "{names:?}");

    // HTML: book page has only the .epub button; list shows "epub".
    let html = get(&app, &format!("/book/{}", ids["epub3"])).await.text();
    assert!(html.contains("Download .epub"));
    assert!(!html.contains("format=zip") && !html.contains("Download .fb2"));
    let rows = get(&app, &format!("/rows?q={}", q("epub three"))).await.text();
    assert!(rows.contains(">epub</a>"), "{rows}");

    // OPDS: epub acquisition only.
    let opds = get(&app, &format!("/opds/search?q={}", q("epub three"))).await.text();
    assert!(opds.contains(&format!("type=\"application/epub+zip\" href=\"/api/books/{}/download\"", ids["epub3"])), "{opds}");
    assert!(!opds.contains("application/fb2+zip") && !opds.contains("application/fb2+xml"));
    let opds = get(&app, &format!("/opds/search?q={}", q("война"))).await.text();
    assert!(opds.contains("application/fb2+zip") && !opds.contains("epub"));
}

#[tokio::test]
async fn covers_from_fb2_and_epub() {
    let (f, ids, app) = setup(true);
    for (key, img, mime) in
        [("onegin", JPEG, "image/jpeg"), ("lcover", PNG, "image/png"), ("epub3", PNG, "image/png"), ("epub2", JPEG, "image/jpeg")]
    {
        let id = ids[key];
        for path in [format!("/books/{id}/cover"), format!("/api/books/{id}/cover")] {
            let r = get(&app, &path).await;
            assert_eq!(r.status, StatusCode::OK, "{key}: {}", r.text());
            assert_eq!(r.body, img, "{key}");
            assert_eq!(r.header("content-type").unwrap(), mime);
            assert_eq!(r.header("cache-control").unwrap(), "private, max-age=86400");
            assert_eq!(r.header("x-content-type-options").unwrap(), "nosniff");
            let etag = r.header("etag").unwrap();
            assert!(etag.starts_with('"') && etag.contains(&id.to_string()));
            // Revalidation without reading the file.
            let r = send(&app, Request::get(&path).header(header::IF_NONE_MATCH, &etag).body(Body::empty()).unwrap()).await;
            assert_eq!(r.status, StatusCode::NOT_MODIFIED);
            assert!(r.body.is_empty());
            assert_eq!(r.header("etag").unwrap(), etag);
        }
    }
    for key in ["nocover", "epub_nocover"] {
        assert_eq!(get(&app, &format!("/books/{}/cover", ids[key])).await.status, StatusCode::NOT_FOUND, "{key}");
    }
    assert_eq!(get(&app, &format!("/books/{}/cover", f.ids["war"])).await.status, StatusCode::NOT_FOUND);
    assert_eq!(get(&app, "/books/999999/cover").await.status, StatusCode::NOT_FOUND);
    assert_eq!(get(&app, &format!("/books/{}/cover", f.ids["evil"])).await.status, StatusCode::FORBIDDEN);
    assert_eq!(get(&app, &format!("/books/{}/cover", f.ids["traversal"])).await.status, StatusCode::FORBIDDEN);

    // Book page shows the cover; OPDS entries link image + thumbnail.
    let html = get(&app, &format!("/book/{}", ids["onegin"])).await.text();
    assert!(html.contains(&format!("<img class=\"cover\" src=\"/books/{}/cover\"", ids["onegin"])), "{html}");
    let opds = get(&app, &format!("/opds/search?q={}", q("онегин"))).await.text();
    assert!(opds.contains(&format!("rel=\"http://opds-spec.org/image\" href=\"/books/{}/cover\"", ids["onegin"])), "{opds}");
    assert!(opds.contains(&format!("rel=\"http://opds-spec.org/image/thumbnail\" href=\"/books/{}/cover\"", ids["onegin"])));
    let v = get(&app, &format!("/api/books/{}", ids["onegin"])).await.json();
    assert_eq!(v["cover_url"], format!("/books/{}/cover", ids["onegin"]));

    // Auth applies to covers too.
    let mut c = config(&f);
    c.password = Some("pw".into());
    let locked = libkeeper_web::router(libkeeper_web::AppState::new(c).unwrap());
    assert_eq!(get(&locked, &format!("/books/{}/cover", ids["onegin"])).await.status, StatusCode::UNAUTHORIZED);
}

#[tokio::test]
async fn added_date_sort_filter_and_display() {
    let (f, ids, app) = setup(true);
    // Sort "added" follows the contract: added_date, author_lc, title_lc, id.
    let conn = writable(&f.db);
    for (order, dir) in [("asc", ""), ("desc", " DESC")] {
        let sql = format!("SELECT id FROM books ORDER BY added_date{dir}, author_lc{dir}, title_lc{dir}, id{dir}");
        let expected: Vec<i64> = conn.prepare(&sql).unwrap().query_map([], |r| r.get(0)).unwrap().map(Result::unwrap).collect();
        for limit in [1, 4, 200] {
            assert_eq!(all_ids(&app, &format!("sort=added&order={order}"), limit).await, expected, "{order} {limit}");
        }
        let sql = format!("SELECT id FROM books ORDER BY added_date{dir}, id{dir}");
        let expected: Vec<i64> = conn.prepare(&sql).unwrap().query_map([], |r| r.get(0)).unwrap().map(Result::unwrap).collect();
        assert_eq!(all_ids(&app, &format!("sort=new&order={order}"), 3).await, expected, "new {order}");
    }
    // Year filters on added_date ('YYYY-01-01' .. 'YYYY-12-31'); NULL never matches.
    assert_eq!(sorted_ids(&app, "added_from=2024&added_to=2024").await, {
        let mut v = vec![ids["onegin"], ids["nocover"]];
        v.sort();
        v
    });
    assert_eq!(sorted_ids(&app, "added_from=2025").await, vec![ids["epub3"]]);
    assert_eq!(sorted_ids(&app, "added_to=2019").await, {
        let mut v = vec![ids["lcover"], ids["epub2"]];
        v.sort();
        v
    });
    assert!(!sorted_ids(&app, "added_to=9999").await.contains(&ids["epub_nocover"]));
    // Display YYYY-MM-DD in the list and on the book page.
    let rows = get(&app, &format!("/rows?q={}", q("онегин"))).await.text();
    assert!(rows.contains(">2024-03-05<"), "{rows}");
    let html = get(&app, &format!("/book/{}", ids["onegin"])).await.text();
    assert!(html.contains("<dd class=\"added\">2024-03-05</dd>"), "{html}");
    assert_eq!(get(&app, &format!("/api/books/{}", ids["onegin"])).await.json()["added_date"], "2024-03-05");
    // OPDS new arrivals: newest added_date first.
    let opds = get(&app, "/opds/new").await.text();
    let first = opds.find("<title>Epub three</title>").unwrap();
    let second = opds.find("<title>Евгений Онегин</title>").unwrap();
    let third = opds.find("<title>No cover</title>").unwrap();
    assert!(first < third && third < second, "same date: higher id first");
    assert!(opds.contains("<updated>2025-01-01T00:00:00Z</updated>"));
}

#[tokio::test]
async fn librusec_link_and_rating() {
    let (f, ids, app) = setup(true);
    let html = get(&app, &format!("/book/{}", ids["onegin"])).await.text();
    assert!(html.contains("href=\"http://lib.rus.ec/b/12345\""), "{html}");
    assert!(html.contains("★★★★☆"));
    let html = get(&app, &format!("/book/{}", f.ids["war"])).await.text();
    assert!(!html.contains("lib.rus.ec"));
    let v = get(&app, &format!("/api/books/{}", ids["onegin"])).await.json();
    assert_eq!(v["librusec_url"], "http://lib.rus.ec/b/12345");
    assert_eq!(v["lib_rate"], 4);
    assert!(get(&app, &format!("/api/books/{}", f.ids["war"])).await.json()["lib_rate"].is_null());
    let rows = get(&app, &format!("/rows?q={}", q("онегин"))).await.text();
    assert!(rows.contains("<small class=\"rate\""), "{rows}");
}

#[tokio::test]
async fn user_data_filters_and_groups() {
    let (f, ids, app) = setup(true);
    let (onegin, epub3, war) = (ids["onegin"], ids["epub3"], f.ids["war"]);

    // Book page: rating, read mark with date, review (escaped), groups.
    let html = send(&app, Request::get(format!("/book/{onegin}")).header(header::COOKIE, "ui_lang=ru").body(Body::empty()).unwrap())
        .await
        .text();
    assert!(html.contains("Моя оценка") && html.contains("★★★★★"), "{html}");
    assert!(html.contains("Прочитано 2024-02-01"));
    assert!(html.contains("Отлично &lt;b&gt;!&lt;/b&gt;"));
    assert!(html.contains("<a href=\"/?group=1\">Избранное</a>") && html.contains("<a href=\"/?group=2\">Классика</a>"), "{html}");
    let html = get(&app, &format!("/book/{}", f.ids["yolka"])).await.text();
    assert!(!html.contains("My rating") && !html.contains("/?group="));

    // API detail.
    let v = get(&app, &format!("/api/books/{onegin}")).await.json();
    assert_eq!(v["user"]["rating"], 5);
    assert_eq!(v["user"]["read"], true);
    assert_eq!(v["user"]["read_date"], "2024-02-01");
    assert_eq!(v["groups"].as_array().unwrap().len(), 2);
    assert_eq!(v["book_key"], "lib:12345");
    assert!(get(&app, &format!("/api/books/{}", f.ids["yolka"])).await.json()["user"].is_null());

    // Filters.
    assert_eq!(sorted_ids(&app, "read=1").await, vec![onegin]);
    let unread = sorted_ids(&app, "read=0").await;
    assert!(!unread.contains(&onegin) && unread.contains(&epub3) && unread.contains(&war));
    assert_eq!(unread.len() + 1, all_ids(&app, "", 200).await.len());
    let mut both = vec![onegin, epub3];
    both.sort();
    assert_eq!(sorted_ids(&app, "rating_min=2").await, both);
    assert_eq!(sorted_ids(&app, "rating_min=5").await, vec![onegin]);
    assert_eq!(sorted_ids(&app, "group=1").await, vec![onegin], "orphan keys are ignored");
    let mut g2 = vec![onegin, war];
    g2.sort();
    assert_eq!(sorted_ids(&app, "group=2").await, g2);
    assert_eq!(sorted_ids(&app, "group=2&read=0").await, vec![war]);
    assert!(sorted_ids(&app, "group=3").await.is_empty());
    assert_eq!(get(&app, "/api/books?read=maybe").await.status, StatusCode::BAD_REQUEST);
    assert_eq!(get(&app, "/api/books?group=x").await.status, StatusCode::BAD_REQUEST);
    assert!(get(&app, "/count?group=2").await.text().contains("Books in view: 2"));

    // Groups: API, HTML page, filter drop-down, OPDS navigation + acquisition.
    let g = get(&app, "/api/groups").await.json();
    assert_eq!(g[0]["id"], 1);
    assert_eq!(g[0]["builtin"], true);
    assert_eq!(g[0]["books"], 1);
    let by_id = |id: i64| g.as_array().unwrap().iter().find(|x| x["id"] == id).unwrap().clone();
    assert_eq!(by_id(2)["books"], 2);
    assert_eq!(by_id(3)["books"], 0);
    let html = get(&app, "/groups").await.text();
    assert!(html.contains("<a href=\"/?group=1\">Favorites</a>") && html.contains("Классика"), "{html}");
    let html = get(&app, "/?group=2").await.text();
    assert!(html.contains("<option value=\"2\" selected>Классика (2)</option>"), "{html}");
    assert!(html.contains("<a href=\"/groups\">Groups</a>"));
    let opds = send(&app, Request::get("/opds/groups").header(header::COOKIE, "ui_lang=be").body(Body::empty()).unwrap()).await.text();
    assert!(opds.contains("<title>Абранае</title>") && opds.contains("href=\"/opds/group/2\""), "{opds}");
    let opds = get(&app, "/opds/group/2").await.text();
    assert!(opds.contains("<title>Классика</title>"));
    assert!(opds.contains("<title>Евгений Онегин</title>") && opds.contains("<title>Война и мир (Эпопея #1)</title>"), "{opds}");
    assert!(!opds.contains("Solaris"));
    assert_eq!(get(&app, "/opds/group/42").await.status, StatusCode::NOT_FOUND);
    let opds = get(&app, "/opds").await.text();
    assert!(opds.contains("href=\"/opds/groups\""));
}

#[tokio::test]
async fn i18n_new_keys_translated() {
    let f = fixture();
    let app = app(&f);
    for (lang, word) in [("ru", "Группы"), ("be", "Групы"), ("en", "Groups")] {
        let html = send(&app, Request::get("/groups").header(header::COOKIE, format!("ui_lang={lang}")).body(Body::empty()).unwrap())
            .await
            .text();
        assert!(html.contains(&format!("<h1>{word}</h1>")), "{lang}");
        assert!(!html.contains("??"), "{lang}: missing translation");
    }
    let html = get(&app, "/").await.text();
    assert!(!html.contains(">??<"));
}
