//! Facets: genres and languages with counts (cached), authors and series by prefix.

use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::Result;
use rusqlite::Connection;
use serde::Serialize;

use crate::search_key::search_key;

const TTL: Duration = Duration::from_secs(600);

#[derive(Debug, Clone, Serialize)]
pub struct Count {
    pub value: String,
    pub count: i64,
}

#[derive(Debug, Clone, Serialize)]
pub struct Facets {
    pub genres: Vec<Count>,
    pub languages: Vec<Count>,
}

/// (lastScan stamp, load time, facets)
type CacheEntry = (Option<String>, Instant, Arc<Facets>);

/// Cache keyed by settings.lastScan (changes after every desktop scan/update) plus a TTL.
#[derive(Default)]
pub struct FacetCache {
    inner: Mutex<Option<CacheEntry>>,
}

impl FacetCache {
    pub fn get_or_load(&self, conn: &Connection) -> Result<Arc<Facets>> {
        let stamp = crate::db::setting(conn, "lastScan")?;
        if let Some((s, at, f)) = self.inner.lock().unwrap().as_ref() {
            if *s == stamp && at.elapsed() < TTL {
                return Ok(Arc::clone(f));
            }
        }
        let f = Arc::new(Facets { genres: genre_counts(conn)?, languages: language_counts(conn)? });
        *self.inner.lock().unwrap() = Some((stamp, Instant::now(), Arc::clone(&f)));
        Ok(f)
    }
}

pub fn genre_counts(conn: &Connection) -> Result<Vec<Count>> {
    let mut stmt = conn.prepare_cached(
        "SELECT genre, count(*) FROM book_genres WHERE genre <> '' GROUP BY genre ORDER BY genre",
    )?;
    let rows = stmt.query_map([], |r| Ok(Count { value: r.get(0)?, count: r.get(1)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

pub fn language_counts(conn: &Connection) -> Result<Vec<Count>> {
    let mut stmt = conn.prepare_cached(
        "SELECT language_lc, count(*) FROM books WHERE language_lc IS NOT NULL AND language_lc <> '' \
         GROUP BY language_lc ORDER BY count(*) DESC, language_lc",
    )?;
    let rows = stmt.query_map([], |r| Ok(Count { value: r.get(0)?, count: r.get(1)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

/// Upper bound for a BINARY-collation prefix range `[key, upper)`.
pub fn prefix_upper(key: &str) -> String {
    format!("{key}\u{10FFFF}")
}

#[derive(Debug, Clone, Serialize)]
pub struct AuthorItem {
    pub id: i64,
    pub name: String,
    pub books: i64,
}

/// Authors whose searchKey(name) starts with searchKey(prefix), ordered by name_lc.
pub fn authors_by_prefix(conn: &Connection, prefix: &str, limit: usize) -> Result<Vec<AuthorItem>> {
    let key = search_key(prefix.trim());
    let mut stmt = conn.prepare_cached(
        "SELECT a.id, a.name, (SELECT count(*) FROM book_authors ba WHERE ba.author_id = a.id) AS n \
         FROM authors a WHERE a.name_lc >= ?1 AND a.name_lc < ?2 AND n > 0 \
         ORDER BY a.name_lc, a.id LIMIT ?3",
    )?;
    let rows = stmt.query_map(rusqlite::params![key, prefix_upper(&key), limit as i64], |r| {
        Ok(AuthorItem { id: r.get(0)?, name: r.get(1)?, books: r.get(2)? })
    })?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

#[derive(Debug, Clone, Serialize)]
pub struct SeriesItem {
    pub name: String,
    pub books: i64,
}

pub fn series_by_prefix(conn: &Connection, prefix: &str, limit: usize) -> Result<Vec<SeriesItem>> {
    let key = search_key(prefix.trim());
    let mut stmt = conn.prepare_cached(
        "SELECT min(series), count(*) FROM books WHERE series_lc >= ?1 AND series_lc < ?2 \
         AND series_lc <> '' GROUP BY series_lc ORDER BY series_lc LIMIT ?3",
    )?;
    let rows = stmt.query_map(rusqlite::params![key, prefix_upper(&key), limit as i64], |r| {
        Ok(SeriesItem { name: r.get(0)?, books: r.get(1)? })
    })?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

/// Drill-down for large lists (OPDS): either the items themselves (few enough) or groups
/// of the next longer prefix.
#[derive(Debug, Clone)]
pub enum Drill<T> {
    Items(Vec<T>),
    /// (prefix, number of items). A group equal to the current prefix lists exact matches.
    Groups(Vec<(String, i64)>),
}

pub const DRILL_MAX_ITEMS: i64 = 100;

pub fn author_drill(conn: &Connection, prefix: &str) -> Result<Drill<AuthorItem>> {
    let key = search_key(prefix);
    let upper = prefix_upper(&key);
    let n = key.chars().count() as i64;
    let total: i64 = conn.query_row(
        "SELECT count(*) FROM authors a WHERE a.name_lc >= ?1 AND a.name_lc < ?2 \
         AND EXISTS (SELECT 1 FROM book_authors ba WHERE ba.author_id = a.id)",
        rusqlite::params![key, upper],
        |r| r.get(0),
    )?;
    if total <= DRILL_MAX_ITEMS || n >= 12 {
        return Ok(Drill::Items(authors_by_prefix(conn, &key, 500)?));
    }
    let mut stmt = conn.prepare_cached(
        "SELECT substr(a.name_lc, 1, ?3) AS p, count(*) FROM authors a \
         WHERE a.name_lc >= ?1 AND a.name_lc < ?2 \
         AND EXISTS (SELECT 1 FROM book_authors ba WHERE ba.author_id = a.id) GROUP BY p ORDER BY p",
    )?;
    let rows = stmt.query_map(rusqlite::params![key, upper, n + 1], |r| Ok((r.get(0)?, r.get(1)?)))?;
    Ok(Drill::Groups(rows.collect::<rusqlite::Result<_>>()?))
}

pub fn series_drill(conn: &Connection, prefix: &str) -> Result<Drill<SeriesItem>> {
    let key = search_key(prefix);
    let upper = prefix_upper(&key);
    let n = key.chars().count() as i64;
    let total: i64 = conn.query_row(
        "SELECT count(DISTINCT series_lc) FROM books WHERE series_lc >= ?1 AND series_lc < ?2 AND series_lc <> ''",
        rusqlite::params![key, upper],
        |r| r.get(0),
    )?;
    if total <= DRILL_MAX_ITEMS || n >= 12 {
        return Ok(Drill::Items(series_by_prefix(conn, &key, 500)?));
    }
    let mut stmt = conn.prepare_cached(
        "SELECT substr(series_lc, 1, ?3) AS p, count(DISTINCT series_lc) FROM books \
         WHERE series_lc >= ?1 AND series_lc < ?2 AND series_lc <> '' GROUP BY p ORDER BY p",
    )?;
    let rows = stmt.query_map(rusqlite::params![key, upper, n + 1], |r| Ok((r.get(0)?, r.get(1)?)))?;
    Ok(Drill::Groups(rows.collect::<rusqlite::Result<_>>()?))
}

/// Authors whose name_lc equals `key` exactly (for a drill group equal to the prefix).
pub fn authors_exact(conn: &Connection, key: &str) -> Result<Vec<AuthorItem>> {
    let mut stmt = conn.prepare_cached(
        "SELECT a.id, a.name, (SELECT count(*) FROM book_authors ba WHERE ba.author_id = a.id) AS n \
         FROM authors a WHERE a.name_lc = ?1 AND n > 0 ORDER BY a.id",
    )?;
    let rows = stmt.query_map([key], |r| Ok(AuthorItem { id: r.get(0)?, name: r.get(1)?, books: r.get(2)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

pub fn series_exact(conn: &Connection, key: &str) -> Result<Vec<SeriesItem>> {
    let mut stmt = conn.prepare_cached(
        "SELECT min(series), count(*) FROM books WHERE series_lc = ?1 GROUP BY series_lc",
    )?;
    let rows = stmt.query_map([key], |r| Ok(SeriesItem { name: r.get(0)?, books: r.get(1)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}
