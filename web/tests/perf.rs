//! Performance smoke test on a synthetic library of the real size (~471k books).
//! Run: cargo test --release --test perf -- --ignored --nocapture
mod common;

use std::time::Instant;

use common::*;
use libkeeper_web::search_key::search_key;
use rusqlite::params;

#[tokio::test]
#[ignore]
async fn large_library_pages_are_fast() {
    let f = fixture();
    let n: i64 = std::env::var("PERF_BOOKS").ok().and_then(|s| s.parse().ok()).unwrap_or(471_000);
    {
        let mut conn = writable(&f.db);
        let t = Instant::now();
        let tx = conn.transaction().unwrap();
        {
            let words = ["война", "мир", "ёлка", "solaris", "звезда", "дорога", "sea", "night", "город", "love"];
            let names = ["Иван Петров", "Анна Смирнова", "John Smith", "Stanisław Lem", "Фёдор Сидоров", "Jane Austen"];
            let genres = ["sf", "prose_classic", "detective", "love_contemporary", "adventure", "child_tale"];
            let langs = ["ru", "en", "be", "uk", "pl"];
            let mut ins = tx
                .prepare(
                    "INSERT INTO books (title, author, genre, series, series_number, year_of_publication, \
                     year_added_to_library, language, archive_path, entry_path, title_lc, author_lc, genre_lc, \
                     language_lc, series_lc, duplicate_of, book_key, added_date) \
                     VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?17,?18,?19)",
                )
                .unwrap();
            let mut bg = tx.prepare("INSERT INTO book_genres VALUES (?1, ?2)").unwrap();
            for i in 0..n {
                let title = format!("{} {} {}", words[(i % 10) as usize], words[((i / 10) % 10) as usize], i);
                let author = format!("{} {}", names[(i % 6) as usize], i % 50_000);
                let genre = genres[(i % 6) as usize];
                let lang = langs[(i % 5) as usize];
                let series = if i % 7 == 0 { Some(format!("Серия {}", i % 3000)) } else { None };
                let year = if i % 11 == 0 { None } else { Some(1900 + i % 120) };
                ins.execute(params![
                    title,
                    author,
                    genre,
                    series,
                    i % 20,
                    year,
                    2000 + i % 25,
                    lang,
                    format!("fb2-{:06}.zip", i / 125),
                    format!("{i}.fb2"),
                    search_key(&title),
                    search_key(&author),
                    genre,
                    lang,
                    series.as_deref().map(search_key),
                    "",
                    if i % 13 == 0 { Some(i) } else { None },
                    format!("lib:{i}"),
                    // Most books share the date of the initial import (worst case for
                    // "new arrivals": added_date DESC, id DESC).
                    if i % 5 != 0 {
                        "2015-06-01".to_owned()
                    } else {
                        format!("{}-{:02}-{:02}", 2016 + i % 9, 1 + i % 12, 1 + i % 28)
                    },
                ])
                .unwrap();
                bg.execute(params![tx.last_insert_rowid(), genre]).unwrap();
            }
        }
        tx.execute_batch(
            "INSERT INTO user_books (book_key, rating, read, updated_at) \
               SELECT book_key, id % 6, (id % 3 = 0), '2024' FROM books WHERE id % 100 = 0; \
             INSERT INTO user_group_books (group_id, book_key, added_at) \
               SELECT 1, book_key, '2024' FROM books WHERE id % 1000 = 0;",
        )
        .unwrap();
        // Schema v5: a few multi-format books (every 2000th book also has a PDF; the real
        // Librusec set is empty, a personal library has a few hundred at most).
        // PERF_FORMAT_OF=0 keeps the set empty (the Librusec case).
        let format_of_every: i64 = std::env::var("PERF_FORMAT_OF").ok().and_then(|s| s.parse().ok()).unwrap_or(2000);
        if format_of_every > 0 {
            tx.execute_batch(&format!(
                "INSERT INTO books (title, author, genre, series, series_number, year_of_publication, \
                   year_added_to_library, language, archive_path, entry_path, title_lc, author_lc, genre_lc, \
                   language_lc, series_lc, book_key, added_date, format, format_of, page_count) \
                 SELECT title, author, genre, series, series_number, year_of_publication, year_added_to_library, \
                   language, 'pdf/' || id || '.pdf', '', title_lc, author_lc, genre_lc, language_lc, series_lc, \
                   'file:pdf/' || id || '.pdf', '2099-01-01', 'pdf', id, 100 \
                 FROM books WHERE id % {format_of_every} = 1; \
                 INSERT INTO book_genres SELECT b.id, g.genre FROM books b JOIN book_genres g ON g.book_id = b.format_of \
                   WHERE b.format_of IS NOT NULL; \
                 UPDATE books SET formats = 'fb2,pdf' WHERE id IN (SELECT format_of FROM books WHERE format_of IS NOT NULL);",
            ))
            .unwrap();
        }
        tx.commit().unwrap();
        conn.execute_batch("ANALYZE").unwrap();
        eprintln!("generated {n} books in {:?}", t.elapsed());
    }
    let app = app(&f);
    let queries = [
        "sort=author",
        "sort=title&order=desc",
        "sort=year",
        "sort=added&order=desc",
        "sort=genre",
        "sort=language",
        "sort=location",
        "hide_dups=1",
        "title=%D0%BC%D0%B8%D1%80",            // мир (FTS)
        "author=lem",                           // FTS
        "q=%D1%81%D0%B5%D1%80%D0%B8%D1%8F%2012", // "серия 12"
        "title=%D0%BC%D0%B8",                   // "ми" (LIKE, 2 chars)
        "title=12345",                          // sparse: Scan budget runs out, FTS set
        "q=99999",                              // sparse, 3 columns
        "author=%D1%81%D0%B8%D0%B4%D0%BE%D1%80%D0%BE%D0%B2%2049999", // "сидоров 49999"
        "genre_code=sf",
        "genre_code=sf&title=12345",
        "lang=be",
        "year_from=1950&year_to=1960",
        "added_from=2020&added_to=2021",
        "sort=new&order=desc&hide_dups=1",      // OPDS new arrivals
        "q=%D0%BC%D0%B8%D1%80%20%D0%B2%D0%BE%D0%B9", // "мир вой" (one FTS MATCH)
        "q=%D0%BC%D0%B8%20123",                 // "ми 123" (LIKE + FTS)
        "read=1",
        "read=0",
        "rating_min=4",
        "group=1",
        "format=pdf",                           // v5: format filter (own format or `formats`)
        "format=fb2&sort=title",
    ];
    let mut worst = std::time::Duration::ZERO;
    for pass in ["cold", "warm"] {
    eprintln!("--- {pass} pass");
    for qs in queries {
        // first page, then 5 more pages via keyset
        let mut after: Option<String> = None;
        let mut times = Vec::new();
        for _ in 0..6 {
            let mut uri = format!("/api/books?limit=100&{qs}");
            if let Some(a) = &after {
                uri.push_str(&format!("&after={}", q(a)));
            }
            let t = Instant::now();
            let r = get(&app, &uri).await;
            let el = t.elapsed();
            assert_eq!(r.status, axum::http::StatusCode::OK);
            times.push(el);
            worst = worst.max(el);
            match r.json()["next"].as_str() {
                Some(n) => after = Some(n.to_owned()),
                None => break,
            }
        }
        eprintln!("{qs:45} {:?}", times.iter().map(|d| d.as_millis()).collect::<Vec<_>>());
    }
    }
    for uri in ["/opds/new", "/api/groups", "/api/genres", "/api/languages", "/api/authors?prefix=%D0%B0%D0%BD", "/opds/authors", "/opds/series"] {
        let t = Instant::now();
        let r = get(&app, uri).await;
        assert_eq!(r.status, axum::http::StatusCode::OK);
        eprintln!("{uri:45} {} ms", t.elapsed().as_millis());
    }
    for uri in ["/count", "/count?lang=be", "/count?genre_code=sf", "/count?format=pdf", "/health"] {
        let t = Instant::now();
        let r = get(&app, uri).await;
        assert_eq!(r.status, axum::http::StatusCode::OK);
        eprintln!("{uri:45} {} ms", t.elapsed().as_millis());
    }
    // A/B on the same data: no hiding (schema v4 queries) vs. the two ways to hide format_of rows.
    let conn = writable(&f.db);
    let cols = libkeeper_web::query::BOOK_COLUMNS;
    let variants = [
        ("none", ""),
        ("NOT IN (partial index)", "WHERE b.id NOT IN (SELECT id FROM books WHERE format_of IS NOT NULL)"),
        ("format_of IS NULL", "WHERE b.format_of IS NULL"),
    ];
    let shapes = [
        ("author page", format!("SELECT {cols} FROM books b {{W}} ORDER BY b.author_lc, b.title_lc, b.id LIMIT 101")),
        ("genre page", format!("SELECT {cols} FROM books b {{W}} ORDER BY b.genre_lc, b.author_lc, b.title_lc, b.id LIMIT 101")),
        ("new arrivals", format!("SELECT {cols} FROM books b {{W}} ORDER BY b.added_date DESC, b.id DESC LIMIT 101")),
        ("count", "SELECT count(*) FROM books b {W}".to_owned()),
    ];
    for (shape, sql) in &shapes {
        let mut line = format!("{shape:14}");
        for (name, w) in &variants {
            let text = sql.replace("{W}", w);
            let mut best = std::time::Duration::MAX;
            for _ in 0..3 {
                let t = Instant::now();
                let mut stmt = conn.prepare(&text).unwrap();
                let n = stmt.query_map([], |_| Ok(())).unwrap().count();
                assert!(n > 0);
                best = best.min(t.elapsed());
            }
            line.push_str(&format!("  {name}: {} ms", best.as_millis()));
        }
        eprintln!("{line}");
    }
    // The hidden-row part of a filtered count must walk the small set, not the filter's matches.
    let hidden_count = "SELECT count(*) FROM books h CROSS JOIN books b WHERE \
        (SELECT 1 FROM book_genres g WHERE g.book_id = b.id AND g.genre IN ('sf') LIMIT 1) IS NOT NULL \
        AND h.format_of IS NOT NULL AND b.id = h.id";
    let t = Instant::now();
    let n: i64 = conn.query_row(hidden_count, [], |r| r.get(0)).unwrap();
    eprintln!("hidden part of count?genre_code=sf: {n} rows, {} ms", t.elapsed().as_millis());
    let mut stmt = conn.prepare(&format!("EXPLAIN QUERY PLAN {hidden_count}")).unwrap();
    for row in stmt.query_map([], |r| r.get::<_, String>(3)).unwrap() {
        eprintln!("  plan: {}", row.unwrap());
    }
    eprintln!("worst page: {worst:?}");
}
