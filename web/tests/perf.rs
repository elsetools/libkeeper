//! Performance smoke test on a synthetic library of the real size (~471k books).
//! Run: cargo test --release --test perf -- --ignored --nocapture
mod common;

use std::time::Instant;

use common::*;
use fb2lib_web::search_key::search_key;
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
                     language_lc, series_lc, dup_key, duplicate_of, book_key, added_date) \
                     VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17,?18,?19)",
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
    eprintln!("worst page: {worst:?}");
}
