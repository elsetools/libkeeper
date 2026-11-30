//! Facets: genres and languages with counts (cached), authors and series by prefix.

use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::Result;
use rusqlite::Connection;
use serde::Serialize;

use crate::db::NOT_FORMAT_OF;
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
    /// Folders of the library (relative paths, parents before children) with book counts.
    pub folders: Vec<Count>,
    /// Whether any book has a Librusec rating (INPX libraries).
    pub has_lib_rate: bool,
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
        let f = Arc::new(Facets {
            genres: genre_counts(conn)?,
            languages: language_counts(conn)?,
            folders: folder_counts(conn)?,
            has_lib_rate: conn.query_row("SELECT EXISTS (SELECT 1 FROM books WHERE lib_rate > 0)", [], |r| r.get(0))?,
        });
        *self.inner.lock().unwrap() = Some((stamp, Instant::now(), Arc::clone(&f)));
        Ok(f)
    }
}

/// `SELECT value, count(*) ... GROUP BY value` over all rows minus the same over the (small,
/// indexed) set of `format_of` rows: as fast as before schema v5, whatever the set size.
fn counts_without_hidden(conn: &Connection, select: &str, hidden_cond: &str) -> Result<Vec<Count>> {
    let run = |sql: &str| -> Result<Vec<(String, i64)>> {
        let mut stmt = conn.prepare_cached(sql)?;
        let rows = stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    };
    let mut all = run(&select.replace("{H}", ""))?;
    let minus: std::collections::HashMap<String, i64> =
        run(&select.replace("{H}", &format!("AND {hidden_cond} IN {NOT_FORMAT_OF}")))?.into_iter().collect();
    if !minus.is_empty() {
        for (v, n) in &mut all {
            *n -= minus.get(v).copied().unwrap_or(0);
        }
        all.retain(|(_, n)| *n > 0);
    }
    Ok(all.into_iter().map(|(value, count)| Count { value, count }).collect())
}

/// At most this many folders are offered in the folder filter.
const MAX_FOLDERS: usize = 5000;

/// Every folder that holds books (an archive's or a loose file's folder, and their parents), with
/// the number of books under it. `archive_path` is relative to the library root.
pub fn folder_counts(conn: &Connection) -> Result<Vec<Count>> {
    let per_file = counts_without_hidden(
        conn,
        "SELECT archive_path, count(*) FROM books WHERE archive_path LIKE '%/%' {H} GROUP BY archive_path",
        "id",
    )?;
    let mut folders: std::collections::BTreeMap<String, i64> = std::collections::BTreeMap::new();
    for c in per_file {
        let mut path = c.value.as_str();
        while let Some((parent, _)) = path.rsplit_once('/') {
            if parent.is_empty() || parent.starts_with('/') {
                break; // absolute paths (library root unknown) are not offered
            }
            *folders.entry(parent.to_owned()).or_default() += c.count;
            path = parent;
        }
    }
    let mut list: Vec<Count> = folders.into_iter().map(|(value, count)| Count { value, count }).collect();
    // By path segments, so sub-folders follow their parent ("a", "a/b", "a b" — not "a", "a b", "a/b").
    list.sort_by(|x, y| x.value.split('/').cmp(y.value.split('/')));
    list.truncate(MAX_FOLDERS);
    Ok(list)
}

pub fn genre_counts(conn: &Connection) -> Result<Vec<Count>> {
    counts_without_hidden(
        conn,
        "SELECT genre, count(*) FROM book_genres WHERE genre <> '' {H} GROUP BY genre ORDER BY genre",
        "book_id",
    )
}

pub fn language_counts(conn: &Connection) -> Result<Vec<Count>> {
    let mut v = counts_without_hidden(
        conn,
        "SELECT language_lc, count(*) FROM books WHERE language_lc IS NOT NULL AND language_lc <> '' {H} \
         GROUP BY language_lc",
        "id",
    )?;
    // Other spellings counted under their code ("sp" → "es", "ru-ru" → "ru"), as `lang=` finds them.
    let mut folded: Vec<Count> = Vec::new();
    for c in v {
        let code = crate::languages::canonical(&c.value);
        match folded.iter_mut().find(|f| f.value == code) {
            Some(f) => f.count += c.count,
            None => folded.push(Count { value: code, count: c.count }),
        }
    }
    folded.sort_by(|a, b| b.count.cmp(&a.count).then_with(|| a.value.cmp(&b.value)));
    Ok(folded)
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
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT a.id, a.name, (SELECT count(*) FROM book_authors ba WHERE ba.author_id = a.id \
         AND ba.book_id NOT IN {NOT_FORMAT_OF}) AS n \
         FROM authors a WHERE a.name_lc >= ?1 AND a.name_lc < ?2 AND n > 0 \
         ORDER BY a.name_lc, a.id LIMIT ?3"
    ))?;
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
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT min(series), count(*) FROM books WHERE series_lc >= ?1 AND series_lc < ?2 \
         AND series_lc <> '' AND id NOT IN {NOT_FORMAT_OF} GROUP BY series_lc ORDER BY series_lc LIMIT ?3"
    ))?;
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
        &format!("SELECT count(*) FROM authors a WHERE a.name_lc >= ?1 AND a.name_lc < ?2 \
         AND EXISTS (SELECT 1 FROM book_authors ba WHERE ba.author_id = a.id AND ba.book_id NOT IN {NOT_FORMAT_OF})"),
        rusqlite::params![key, upper],
        |r| r.get(0),
    )?;
    if total <= DRILL_MAX_ITEMS || n >= 12 {
        return Ok(Drill::Items(authors_by_prefix(conn, &key, 500)?));
    }
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT substr(a.name_lc, 1, ?3) AS p, count(*) FROM authors a \
         WHERE a.name_lc >= ?1 AND a.name_lc < ?2 \
         AND EXISTS (SELECT 1 FROM book_authors ba WHERE ba.author_id = a.id AND ba.book_id NOT IN {NOT_FORMAT_OF}) GROUP BY p ORDER BY p"
    ))?;
    let rows = stmt.query_map(rusqlite::params![key, upper, n + 1], |r| Ok((r.get(0)?, r.get(1)?)))?;
    Ok(Drill::Groups(rows.collect::<rusqlite::Result<_>>()?))
}

pub fn series_drill(conn: &Connection, prefix: &str) -> Result<Drill<SeriesItem>> {
    let key = search_key(prefix);
    let upper = prefix_upper(&key);
    let n = key.chars().count() as i64;
    let total: i64 = conn.query_row(
        &format!(
            "SELECT count(DISTINCT series_lc) FROM books WHERE series_lc >= ?1 AND series_lc < ?2 \
             AND series_lc <> '' AND id NOT IN {NOT_FORMAT_OF}"
        ),
        rusqlite::params![key, upper],
        |r| r.get(0),
    )?;
    if total <= DRILL_MAX_ITEMS || n >= 12 {
        return Ok(Drill::Items(series_by_prefix(conn, &key, 500)?));
    }
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT substr(series_lc, 1, ?3) AS p, count(DISTINCT series_lc) FROM books \
         WHERE series_lc >= ?1 AND series_lc < ?2 AND series_lc <> '' AND id NOT IN {NOT_FORMAT_OF} \
         GROUP BY p ORDER BY p"
    ))?;
    let rows = stmt.query_map(rusqlite::params![key, upper, n + 1], |r| Ok((r.get(0)?, r.get(1)?)))?;
    Ok(Drill::Groups(rows.collect::<rusqlite::Result<_>>()?))
}

/// Authors whose name_lc equals `key` exactly (for a drill group equal to the prefix).
pub fn authors_exact(conn: &Connection, key: &str) -> Result<Vec<AuthorItem>> {
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT a.id, a.name, (SELECT count(*) FROM book_authors ba WHERE ba.author_id = a.id \
         AND ba.book_id NOT IN {NOT_FORMAT_OF}) AS n \
         FROM authors a WHERE a.name_lc = ?1 AND n > 0 ORDER BY a.id"
    ))?;
    let rows = stmt.query_map([key], |r| Ok(AuthorItem { id: r.get(0)?, name: r.get(1)?, books: r.get(2)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

pub fn series_exact(conn: &Connection, key: &str) -> Result<Vec<SeriesItem>> {
    let mut stmt = conn.prepare_cached(&format!(
        "SELECT min(series), count(*) FROM books WHERE series_lc = ?1 AND id NOT IN {NOT_FORMAT_OF} \
         GROUP BY series_lc"
    ))?;
    let rows = stmt.query_map([key], |r| Ok(SeriesItem { name: r.get(0)?, books: r.get(1)? }))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}
