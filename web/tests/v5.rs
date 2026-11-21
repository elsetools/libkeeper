//! Schema v5: more formats, multi-format books (format_of / formats), page_count.
mod common;

use std::collections::HashMap;

use axum::http::StatusCode;
use common::*;

/// Bytes of a fake file in `format` (content does not matter to the server).
fn fake(format: &str, n: usize) -> Vec<u8> {
    let mut v = format!("%{}-fake-file\n", format.to_uppercase()).into_bytes();
    // Larger than one stream chunk for pdf, so the streamed download spans several chunks.
    v.extend((0..n).map(|i| (i % 251) as u8));
    v
}

const PDF_SIZE: usize = 600 * 1024;

/// Adds:
/// * `multi` (plain EPUB with a cover, formats "epub,pdf", author "Multi Author", series "Multi series",
///   language "eo", genre comp_db) and `multi_pdf` (its PDF: format_of = multi, page_count 321);
/// * `scan` (a single PDF, page_count 12);
/// * `two` (plain FB2, formats "fb2,djvu") and `two_djvu` (its DjVu);
/// * `single_<fmt>` for every non-fb2/epub format.
fn add_v5_books(f: &mut Fixture) -> HashMap<String, i64> {
    std::fs::create_dir_all(f.lib.join("formats")).unwrap();
    let files: Vec<(&str, Vec<u8>)> = vec![
        ("formats/Multi.epub", epub(Some(PNG), true)),
        ("formats/Multi.pdf", fake("pdf", PDF_SIZE)),
        ("formats/scan.pdf", fake("pdf", 10)),
        ("formats/Two.fb2", fb2("Two")),
        ("formats/Two.djvu", fake("djvu", 10)),
    ];
    for (p, d) in &files {
        std::fs::write(f.lib.join(p), d).unwrap();
    }
    let conn = writable(&f.db);
    let mut ids = HashMap::new();
    let multi = insert(
        &conn,
        &B {
            title: "Multi format book",
            authors: &["Multi Author"],
            genres: &["comp_db"],
            series: Some("Multi series"),
            language: Some("eo"),
            format: "epub",
            formats: Some("epub,pdf"),
            archive: "formats/Multi.epub".into(),
            added_date: Some("2030-01-01"),
            ..Default::default()
        },
    );
    ids.insert("multi".to_owned(), multi);
    let multi_pdf = insert(
        &conn,
        &B {
            title: "Multi format book",
            authors: &["Multi Author"],
            genres: &["comp_db"],
            series: Some("Multi series"),
            language: Some("eo"),
            format: "pdf",
            format_of: Some(multi),
            page_count: Some(321),
            archive: "formats/Multi.pdf".into(),
            // Newest of all: must still not show up in "new arrivals".
            added_date: Some("2031-01-01"),
            ..Default::default()
        },
    );
    ids.insert("multi_pdf".to_owned(), multi_pdf);
    ids.insert(
        "scan".to_owned(),
        insert(
            &conn,
            &B {
                title: "Scanned manual",
                authors: &["Scanner"],
                format: "pdf",
                page_count: Some(12),
                archive: "formats/scan.pdf".into(),
                ..Default::default()
            },
        ),
    );
    let two = insert(
        &conn,
        &B { title: "Two files", authors: &["Twin"], formats: Some("fb2,djvu"), archive: "formats/Two.fb2".into(), ..Default::default() },
    );
    ids.insert("two".to_owned(), two);
    ids.insert(
        "two_djvu".to_owned(),
        insert(
            &conn,
            &B { title: "Two files", authors: &["Twin"], format: "djvu", format_of: Some(two), archive: "formats/Two.djvu".into(), ..Default::default() },
        ),
    );
    for fmt in ["pdf", "djvu", "mobi", "azw3", "rtf", "doc", "docx", "chm"] {
        let path = format!("formats/single.{fmt}");
        std::fs::write(f.lib.join(&path), fake(fmt, 5)).unwrap();
        let id = insert(
            &conn,
            &B {
                title: Box::leak(format!("Single {fmt}").into_boxed_str()),
                authors: &["Single Author"],
                format: Box::leak(fmt.to_owned().into_boxed_str()),
                archive: path,
                ..Default::default()
            },
        );
        ids.insert(format!("single_{fmt}"), id);
    }
    // Both rows of the multi-format book are in Favorites (by book_key): counts as one book.
    conn.execute_batch(
        "INSERT INTO user_group_books (group_id, book_key, added_at) \
         SELECT 1, book_key, '2024' FROM books WHERE title = 'Multi format book'",
    )
    .unwrap();
    ids
}

fn setup() -> (Fixture, HashMap<String, i64>, axum::Router) {
    let mut f = fixture();
    let ids = add_v5_books(&mut f);
    let app = app(&f);
    (f, ids, app)
}

fn book_json(v: &serde_json::Value, id: i64) -> serde_json::Value {
    v["books"].as_array().unwrap().iter().find(|b| b["id"] == id).cloned().unwrap_or_else(|| panic!("book {id} not in {v}"))
}

#[tokio::test]
async fn format_of_rows_are_hidden_everywhere() {
    let (f, ids, app) = setup();
    let hidden = [ids["multi_pdf"], ids["two_djvu"]];
    let conn = writable(&f.db);
    let (rows, primaries): (i64, i64) = conn
        .query_row("SELECT count(*), count(*) FILTER (WHERE format_of IS NULL) FROM books", [], |r| Ok((r.get(0)?, r.get(1)?)))
        .unwrap();
    assert_eq!(rows - primaries, 2);

    // Lists (every sort), search, totals.
    for sort in ["author", "title", "genre", "year", "added", "language", "location", "id", "new", "series"] {
        let all = all_ids(&app, &format!("sort={sort}"), 7).await;
        assert_eq!(all.len() as i64, primaries, "sort={sort}");
        assert!(!all.iter().any(|id| hidden.contains(id)), "sort={sort}");
    }
    for query in ["q=multi", "title=multi", "author=multi", "series=multi", "lang=eo", "genre_code=comp_db", "format=pdf", "group=1"] {
        let v = get(&app, &format!("/api/books?total=1&{query}")).await.json();
        assert!(!ids_of(&v).iter().any(|id| hidden.contains(id)), "{query}: {v}");
        assert_eq!(v["total"].as_i64().unwrap(), ids_of(&v).len() as i64, "{query}");
    }
    assert_eq!(ids_of(&get(&app, "/api/books?q=multi").await.json()), vec![ids["multi"]]);
    let v = get(&app, "/api/books?total=1").await.json();
    assert_eq!(v["total"], primaries);
    assert!(get(&app, "/count").await.text().contains(&format!("Books in view: {primaries}")));
    assert_eq!(get(&app, "/health").await.json()["books"], primaries);

    // Facets.
    let genres = get(&app, "/api/genres").await.json();
    let db = genres.as_array().unwrap().iter().find(|g| g["code"] == "comp_db").unwrap();
    assert_eq!(db["count"], 1);
    let langs = get(&app, "/api/languages").await.json();
    let eo = langs.as_array().unwrap().iter().find(|g| g["value"] == "eo").unwrap();
    assert_eq!(eo["count"], 1);
    let authors = get(&app, "/api/authors?prefix=multi").await.json();
    assert_eq!(authors[0]["books"], 1, "{authors}");
    let authors = get(&app, "/api/authors?prefix=twin").await.json();
    assert_eq!(authors[0]["books"], 1, "{authors}");
    let series = get(&app, "/api/series?prefix=multi").await.json();
    assert_eq!(series[0]["books"], 1, "{series}");
    let groups = get(&app, "/api/groups").await.json();
    assert_eq!(groups[0]["books"], 1, "{groups}");

    // OPDS feeds.
    let author_id = authors_id(&app, "multi").await;
    for uri in [
        "/opds/new".to_owned(),
        "/opds/search?q=multi".to_owned(),
        format!("/opds/author/{author_id}"),
        "/opds/genre/comp_db".to_owned(),
        format!("/opds/series/books?name={}", q("Multi series")),
        "/opds/group/1".to_owned(),
    ] {
        let x = get(&app, &uri).await.text();
        assert!(x.contains(&format!("urn:libkeeper:book:{}<", ids["multi"])), "{uri}: {x}");
        for h in hidden {
            assert!(!x.contains(&format!("urn:libkeeper:book:{h}<")), "{uri} shows format_of row {h}");
        }
    }
    let x = get(&app, "/opds/series?prefix=multi").await.text();
    assert!(x.contains("Multi series"), "{x}");

    // HTML: the format_of row's page shows the book itself.
    let r = get(&app, &format!("/book/{}", ids["multi_pdf"])).await;
    assert!(r.status.is_redirection(), "{}", r.status);
    assert_eq!(r.header("location").unwrap(), format!("/book/{}", ids["multi"]));
    // The JSON API still describes it and points to its book.
    let v = get(&app, &format!("/api/books/{}", ids["multi_pdf"])).await.json();
    assert_eq!(v["format_of"], ids["multi"]);
    assert_eq!(v["format"], "pdf");
}

async fn authors_id(app: &axum::Router, prefix: &str) -> i64 {
    get(app, &format!("/api/authors?prefix={prefix}")).await.json()[0]["id"].as_i64().unwrap()
}

fn ids_of(v: &serde_json::Value) -> Vec<i64> {
    ids(v)
}

#[tokio::test]
async fn format_filter_uses_formats() {
    let (_f, ids, app) = setup();
    let sorted = |mut v: Vec<i64>| {
        v.sort();
        v
    };
    let pdf = sorted(all_ids(&app, "format=pdf", 50).await);
    assert_eq!(pdf, sorted(vec![ids["multi"], ids["scan"], ids["single_pdf"]]));
    let djvu = sorted(all_ids(&app, "format=DJVU", 50).await);
    assert_eq!(djvu, sorted(vec![ids["two"], ids["single_djvu"]]));
    let epub = all_ids(&app, "format=epub", 50).await;
    assert_eq!(epub, vec![ids["multi"]]);
    let fb2 = all_ids(&app, "format=fb2", 200).await;
    assert!(fb2.contains(&ids["two"]) && !fb2.contains(&ids["multi"]) && !fb2.contains(&ids["scan"]));
    assert_eq!(all_ids(&app, "format=docx", 50).await, vec![ids["single_docx"]]);
    assert_eq!(all_ids(&app, "format=pdf&q=multi", 50).await, vec![ids["multi"]]);
    assert!(all_ids(&app, "format=fb3", 50).await.is_empty());
    for bad in ["%25", "a_b", "pdf,epub", "..%2Fx"] {
        assert_eq!(get(&app, &format!("/api/books?format={bad}")).await.status, StatusCode::BAD_REQUEST, "{bad}");
    }
    // /count and OPDS-backed queries use the same filter.
    assert!(get(&app, "/count?format=pdf").await.text().contains("Books in view: 3"));

    // HTML filter offers every format and keeps the selection.
    let html = get(&app, "/?format=pdf").await.text();
    for f in libkeeper_web::formats::ALL {
        assert!(html.contains(&format!("<option value=\"{f}\"")), "{f}");
    }
    assert!(html.contains("<option value=\"pdf\" selected>PDF</option>"), "{html}");
}

#[tokio::test]
async fn book_json_has_formats_and_page_count() {
    let (f, ids, app) = setup();
    let v = get(&app, "/api/books?q=multi").await.json();
    let b = book_json(&v, ids["multi"]);
    assert_eq!(b["format"], "epub");
    assert_eq!(b["formats"], serde_json::json!(["epub", "pdf"]));
    assert!(b.get("page_count").is_none(), "{b}");
    let v = get(&app, &format!("/api/books?q={}", q("scanned"))).await.json();
    let b = book_json(&v, ids["scan"]);
    assert_eq!(b["formats"], serde_json::json!(["pdf"]));
    assert_eq!(b["page_count"], 12);
    let v = get(&app, &format!("/api/books?q={}", q("война"))).await.json();
    assert_eq!(book_json(&v, f.ids["war"])["formats"], serde_json::json!(["fb2"]));

    // Detail: every file of the book with its download URL.
    let d = get(&app, &format!("/api/books/{}", ids["multi"])).await.json();
    assert_eq!(d["formats"], serde_json::json!(["epub", "pdf"]));
    let files = d["files"].as_array().unwrap();
    assert_eq!(files.len(), 2, "{d}");
    assert_eq!(files[0]["id"], ids["multi"]);
    assert_eq!(files[0]["download_url"], format!("/api/books/{}/download", ids["multi"]));
    assert_eq!(files[1]["id"], ids["multi_pdf"]);
    assert_eq!(files[1]["format"], "pdf");
    assert_eq!(files[1]["page_count"], 321);
    assert_eq!(files[1]["size"], 1000);
    assert_eq!(files[1]["download_url"], format!("/api/books/{}/download?format=pdf", ids["multi"]));
    assert!(d.get("format_of").is_none());
    // The format_of row lists the same files.
    let d2 = get(&app, &format!("/api/books/{}", ids["multi_pdf"])).await.json();
    assert_eq!(d2["files"], d["files"]);
    let d = get(&app, &format!("/api/books/{}", f.ids["war"])).await.json();
    assert_eq!(d["files"].as_array().unwrap().len(), 1);
}

#[tokio::test]
async fn downloads_every_format_with_mime_and_extension() {
    let (f, ids, app) = setup();
    let mime = [
        ("pdf", "application/pdf"),
        ("djvu", "image/vnd.djvu"),
        ("mobi", "application/x-mobipocket-ebook"),
        ("azw3", "application/vnd.amazon.ebook"),
        ("rtf", "application/rtf"),
        ("doc", "application/msword"),
        ("docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"),
        ("chm", "application/vnd.ms-htmlhelp"),
    ];
    for (fmt, m) in mime {
        let id = ids[&format!("single_{fmt}")];
        let r = get(&app, &format!("/api/books/{id}/download")).await;
        assert_eq!(r.status, StatusCode::OK, "{fmt}: {}", r.text());
        assert_eq!(r.header("content-type").unwrap(), m, "{fmt}");
        assert_eq!(r.body, fake(fmt, 5), "{fmt}");
        let cd = r.header("content-disposition").unwrap();
        assert!(cd.contains(&format!("filename=\"{id}.{fmt}\"")) && cd.contains(&format!("Single%20{fmt}%2E{fmt}")), "{cd}");
        // Its own format by name works too; fb2-only zip does not.
        assert_eq!(get(&app, &format!("/api/books/{id}/download?format={fmt}")).await.status, StatusCode::OK);
        assert_eq!(get(&app, &format!("/api/books/{id}/download?format=zip")).await.status, StatusCode::BAD_REQUEST);
    }

    // A sibling format of a multi-format book (streamed: larger than one chunk).
    let multi = ids["multi"];
    let r = get(&app, &format!("/api/books/{multi}/download?format=pdf")).await;
    assert_eq!(r.status, StatusCode::OK, "{}", r.text());
    assert_eq!(r.header("content-type").unwrap(), "application/pdf");
    assert_eq!(r.header("content-length").unwrap(), (fake("pdf", PDF_SIZE).len()).to_string());
    assert_eq!(r.body, fake("pdf", PDF_SIZE));
    let cd = r.header("content-disposition").unwrap();
    assert!(cd.contains(&format!("filename=\"{multi}.pdf\"")) && cd.contains("Multi%20format%20book%2Epdf"), "{cd}");
    // Default = the book's own (preferred) file.
    let r = get(&app, &format!("/api/books/{multi}/download")).await;
    assert_eq!(r.header("content-type").unwrap(), "application/epub+zip");
    assert_eq!(r.body, epub(Some(PNG), true));
    // Formats the book does not have.
    for fmt in ["djvu", "fb2", "zip", "exe"] {
        assert_eq!(get(&app, &format!("/api/books/{multi}/download?format={fmt}")).await.status, StatusCode::BAD_REQUEST, "{fmt}");
    }
    // The format_of row's own id downloads its file; ?format reaches its siblings.
    let sib = ids["multi_pdf"];
    assert_eq!(get(&app, &format!("/api/books/{sib}/download")).await.header("content-type").unwrap(), "application/pdf");
    assert_eq!(get(&app, &format!("/api/books/{sib}/download?format=epub")).await.body, epub(Some(PNG), true));

    // FB2 primary with a DjVu sibling: fb2, fb2.zip and djvu.
    let two = ids["two"];
    let r = get(&app, &format!("/api/books/{two}/download?format=djvu")).await;
    assert_eq!(r.header("content-type").unwrap(), "image/vnd.djvu");
    assert_eq!(r.body, fake("djvu", 10));
    let r = get(&app, &format!("/api/books/{two}/download")).await;
    assert_eq!(r.header("content-type").unwrap(), "application/x-fictionbook+xml");
    assert_eq!(r.body, fb2("Two"));
    let r = get(&app, &format!("/api/books/{}/download?format=zip", ids["two_djvu"])).await;
    assert_eq!(r.header("content-type").unwrap(), "application/zip");

    // Path safety still applies to streamed files.
    let conn = writable(&f.db);
    conn.execute("UPDATE books SET archive_path = '../outside/evil.rtf' WHERE id = ?1", [ids["single_rtf"]]).unwrap();
    drop(conn);
    let r = get(&app, &format!("/api/books/{}/download", ids["single_rtf"])).await;
    assert_eq!(r.status, StatusCode::FORBIDDEN);
    std::fs::remove_file(f.lib.join("formats/single.chm")).unwrap();
    assert_eq!(get(&app, &format!("/api/books/{}/download", ids["single_chm"])).await.status, StatusCode::NOT_FOUND);
}

#[tokio::test]
async fn covers_for_new_formats() {
    let (f, ids, app) = setup();
    // A plain PDF has no cover; the file is not even opened (it may be huge).
    std::fs::write(f.lib.join("formats/scan.pdf"), b"").unwrap();
    std::fs::remove_file(f.lib.join("formats/single.djvu")).unwrap();
    for key in ["scan", "single_djvu", "single_mobi"] {
        let r = get(&app, &format!("/books/{}/cover", ids[key])).await;
        assert_eq!(r.status, StatusCode::NOT_FOUND, "{key}");
    }
    // Multi-format book: the cover comes from its EPUB, also for the PDF row.
    for key in ["multi", "multi_pdf"] {
        let r = get(&app, &format!("/books/{}/cover", ids[key])).await;
        assert_eq!(r.status, StatusCode::OK, "{key}: {}", r.text());
        assert_eq!(r.header("content-type").unwrap(), "image/png");
        assert_eq!(r.body, PNG);
    }
}

#[tokio::test]
async fn opds_links_every_format() {
    let (_f, ids, app) = setup();
    let x = get(&app, "/opds/search?q=multi").await.text();
    let acq = "rel=\"http://opds-spec.org/acquisition/open-access\"";
    let multi = ids["multi"];
    assert!(x.contains(&format!("{acq} type=\"application/epub+zip\" href=\"/api/books/{multi}/download\"")), "{x}");
    assert!(x.contains(&format!("{acq} type=\"application/pdf\" href=\"/api/books/{multi}/download?format=pdf\"")), "{x}");
    assert!(!x.contains("fb2+"), "{x}");
    let x = get(&app, &format!("/opds/search?q={}", q("two files"))).await.text();
    let two = ids["two"];
    for (t, h) in [
        ("application/fb2+xml", format!("/api/books/{two}/download")),
        ("application/fb2+zip", format!("/api/books/{two}/download?format=zip")),
        ("image/vnd.djvu", format!("/api/books/{two}/download?format=djvu")),
    ] {
        assert!(x.contains(&format!("{acq} type=\"{t}\" href=\"{h}\"")), "{t}: {x}");
    }
    let x = get(&app, &format!("/opds/search?q={}", q("single docx"))).await.text();
    assert!(x.contains("type=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document\""), "{x}");
}

#[tokio::test]
async fn html_shows_formats() {
    let (_f, ids, app) = setup();
    let multi = ids["multi"];
    let rows = get(&app, "/rows?q=multi").await.text();
    assert!(rows.contains(&format!("href=\"/api/books/{multi}/download\" title=\"Download .epub\" download>epub</a>")), "{rows}");
    assert!(rows.contains(&format!("href=\"/api/books/{multi}/download?format=pdf\" title=\"Download .pdf\" download>pdf</a>")), "{rows}");
    let html = get(&app, &format!("/book/{multi}")).await.text();
    assert!(html.contains("Download .epub") && html.contains("Download .pdf"), "{html}");
    assert!(html.contains(">EPUB</a> · <a") && html.contains(">PDF</a>"), "{html}");
    assert!(html.contains("<dd class=\"pages\">321</dd>"), "{html}");
    assert!(!html.contains("format=zip"));
    let html = get(&app, &format!("/book/{}", ids["two"])).await.text();
    assert!(html.contains("Download .fb2") && html.contains("Download .fb2.zip") && html.contains("Download .djvu"), "{html}");
    for lang in ["ru", "be"] {
        let r = send(
            &app,
            axum::http::Request::get(format!("/book/{multi}"))
                .header("cookie", format!("ui_lang={lang}"))
                .body(axum::body::Body::empty())
                .unwrap(),
        )
        .await
        .text();
        assert!(!r.contains("??"), "{lang}");
    }
}

#[tokio::test]
async fn skip_and_filter_strategies_agree() {
    let (_f, ids, app) = setup();
    let queries =
        ["sort=author", "sort=new&order=desc", "sort=title&order=desc", "q=multi", "format=pdf", "lang=eo", "genre_code=comp_db", "group=1", "q=two"];
    let mut results = Vec::new();
    // SKIP_MAX: the 2 format_of rows are skipped in Rust; 1: "too many" => `format_of IS NULL` in SQL.
    for limit in [libkeeper_web::query::SKIP_MAX, 1] {
        libkeeper_web::query::set_skip_limit(limit);
        let mut r = Vec::new();
        for query in queries {
            // Small pages so that hidden rows fall on page boundaries.
            for page in [1, 2, 3, 50] {
                r.push(all_ids(&app, query, page).await);
            }
            r.push(vec![get(&app, &format!("/api/books?total=1&{query}")).await.json()["total"].as_i64().unwrap()]);
        }
        r.push(vec![get(&app, "/api/books?total=1").await.json()["total"].as_i64().unwrap()]);
        results.push(r);
    }
    libkeeper_web::query::set_skip_limit(libkeeper_web::query::SKIP_MAX);
    assert_eq!(results[0], results[1]);
    for r in &results[0] {
        assert!(!r.contains(&ids["multi_pdf"]) && !r.contains(&ids["two_djvu"]));
    }
}
