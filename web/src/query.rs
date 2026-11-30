//! Filter -> SQL, ordering and keyset pagination (docs/schema.md "Ordering").

use anyhow::{bail, Result};
use base64::Engine;
use rusqlite::types::{Value, ValueRef};
use rusqlite::{params_from_iter, Connection};
use serde::{Deserialize, Serialize};

use crate::search_key::{contains_pattern, search_key};

pub const DEFAULT_LIMIT: usize = 50;
pub const MAX_LIMIT: usize = 200;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Sort {
    Title,
    #[default]
    Author,
    Genre,
    Year,
    Added,
    Language,
    Location,
    /// `id` only (OPDS "new arrivals", newest first with `desc`).
    Id,
    /// `series_number, title_lc, id` (books of one series).
    Series,
    /// `added_date, id` (OPDS "new arrivals", newest first with `desc`).
    New,
}

impl Sort {
    pub fn parse(s: &str) -> Option<Sort> {
        Some(match s {
            "title" => Sort::Title,
            "author" => Sort::Author,
            "genre" => Sort::Genre,
            "year" => Sort::Year,
            "added" => Sort::Added,
            "language" => Sort::Language,
            "location" => Sort::Location,
            "id" => Sort::Id,
            "series" => Sort::Series,
            "new" => Sort::New,
            _ => return None,
        })
    }

    pub fn as_str(self) -> &'static str {
        match self {
            Sort::Title => "title",
            Sort::Author => "author",
            Sort::Genre => "genre",
            Sort::Year => "year",
            Sort::Added => "added",
            Sort::Language => "language",
            Sort::Location => "location",
            Sort::Id => "id",
            Sort::Series => "series",
            Sort::New => "new",
        }
    }

    /// Columns of the ORDER BY before the final `id`.
    pub fn columns(self) -> &'static [&'static str] {
        match self {
            Sort::Title => &["title_lc", "author_lc"],
            Sort::Author => &["author_lc", "title_lc"],
            Sort::Genre => &["genre_lc", "author_lc", "title_lc"],
            Sort::Year => &["year_of_publication", "author_lc", "title_lc"],
            Sort::Added => &["added_date", "author_lc", "title_lc"],
            Sort::Language => &["language_lc", "author_lc", "title_lc"],
            Sort::Location => &["archive_path", "entry_path"],
            Sort::Id => &[],
            Sort::Series => &["series_number", "title_lc"],
            Sort::New => &["added_date"],
        }
    }
}

/// Raw query-string parameters (all optional strings so that empty HTML form fields work).
#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(default)]
pub struct BookParams {
    /// "Search everything": every word must be a substring of title, author or series.
    pub q: Option<String>,
    pub title: Option<String>,
    pub author: Option<String>,
    pub series: Option<String>,
    /// Substring of the genre string.
    pub genre: Option<String>,
    /// Exact FB2 genre code (via book_genres).
    pub genre_code: Option<String>,
    /// Substring of the language.
    pub language: Option<String>,
    /// Exact language (language_lc = searchKey(lang)).
    pub lang: Option<String>,
    pub author_id: Option<String>,
    /// Exact series name.
    pub series_exact: Option<String>,
    pub year_from: Option<String>,
    pub year_to: Option<String>,
    pub added_from: Option<String>,
    pub added_to: Option<String>,
    pub hide_dups: Option<String>,
    /// `1` = marked read, `0` = not marked read (user data).
    pub read: Option<String>,
    /// Minimum user rating 1..5.
    pub rating_min: Option<String>,
    /// User group id (`user_groups.id`).
    pub group: Option<String>,
    /// Book has a file in this format (`fb2`, `epub`, `pdf`, ...; own format or `formats`).
    pub format: Option<String>,
    /// Annotation contains (Unicode-folded, no index: scans every book).
    pub annotation: Option<String>,
    /// Keywords contain (Unicode-folded, no index).
    pub keywords: Option<String>,
    /// Added in the last N days ("new arrivals").
    pub added_days: Option<String>,
    /// Minimum Librusec rating 1..5.
    pub lib_rate_min: Option<String>,
    /// Folder of the library (relative, e.g. `history/war`): books under it.
    pub folder: Option<String>,
    /// Words in the books' text (the desktop's full-text index, `<db>.fulltext.sqlite`).
    pub fulltext: Option<String>,
    /// `1` = also in another collection, `2` = only in this one (several collections).
    pub also_in: Option<String>,
    pub sort: Option<String>,
    pub order: Option<String>,
    pub after: Option<String>,
    pub limit: Option<String>,
}

#[derive(Debug, Clone, Default)]
pub struct Filter {
    pub q: Option<String>,
    pub title: Option<String>,
    pub author: Option<String>,
    pub series: Option<String>,
    pub genre: Option<String>,
    pub genre_code: Option<String>,
    pub language: Option<String>,
    pub lang: Option<String>,
    pub author_id: Option<i64>,
    pub series_exact: Option<String>,
    pub year_from: Option<i64>,
    pub year_to: Option<i64>,
    pub added_from: Option<i64>,
    pub added_to: Option<i64>,
    pub hide_dups: bool,
    pub read: Option<bool>,
    pub rating_min: Option<i64>,
    pub group: Option<i64>,
    pub format: Option<String>,
    pub annotation: Option<String>,
    pub keywords: Option<String>,
    pub added_days: Option<i64>,
    pub lib_rate_min: Option<i64>,
    pub folder: Option<String>,
    /// `read=opened`: opened from the desktop app (user_books.opened_at).
    pub opened: bool,
    /// Text of the `fulltext` / `also_in` filters; resolved into the sets below before querying.
    pub fulltext: Option<String>,
    pub also_in: Option<i64>,
    /// Only books with these `book_key`s (or whose other-format rows have them).
    pub only_keys: Option<std::sync::Arc<Vec<String>>>,
    /// Only / never these book ids.
    pub only_ids: Option<std::sync::Arc<Vec<i64>>>,
    pub exclude_ids: Option<std::sync::Arc<Vec<i64>>>,
    /// A condition that cannot match (e.g. a filter the database has no data for).
    pub impossible: bool,
}

#[derive(Debug, Clone)]
pub struct Page {
    pub filter: Filter,
    pub sort: Sort,
    pub desc: bool,
    pub after: Option<Cursor>,
    pub limit: usize,
}

fn nonempty(s: &Option<String>) -> Option<String> {
    s.as_deref().map(str::trim).filter(|s| !s.is_empty()).map(str::to_owned)
}

fn int(name: &str, s: &Option<String>) -> Result<Option<i64>> {
    match nonempty(s) {
        None => Ok(None),
        Some(v) => match v.parse() {
            Ok(n) => Ok(Some(n)),
            Err(_) => bail!("parameter {name} must be an integer"),
        },
    }
}

impl BookParams {
    pub fn to_page(&self) -> Result<Page> {
        let filter = Filter {
            q: nonempty(&self.q),
            title: nonempty(&self.title),
            author: nonempty(&self.author),
            series: nonempty(&self.series),
            genre: nonempty(&self.genre),
            genre_code: nonempty(&self.genre_code),
            language: nonempty(&self.language),
            lang: nonempty(&self.lang),
            author_id: int("author_id", &self.author_id)?,
            series_exact: nonempty(&self.series_exact),
            year_from: int("year_from", &self.year_from)?,
            year_to: int("year_to", &self.year_to)?,
            added_from: int("added_from", &self.added_from)?,
            added_to: int("added_to", &self.added_to)?,
            hide_dups: matches!(nonempty(&self.hide_dups).as_deref(), Some("1" | "on" | "true" | "yes")),
            read: match nonempty(&self.read).as_deref() {
                None | Some("opened") => None,
                Some("1" | "true" | "yes") => Some(true),
                Some("0" | "false" | "no") => Some(false),
                Some(_) => bail!("parameter read must be 1, 0 or opened"),
            },
            opened: nonempty(&self.read).as_deref() == Some("opened"),
            rating_min: int("rating_min", &self.rating_min)?,
            group: int("group", &self.group)?,
            format: match nonempty(&self.format).map(|f| f.to_ascii_lowercase()) {
                None => None,
                Some(f) if crate::formats::is_valid(&f) => Some(f),
                Some(f) => bail!("invalid format {f:?}"),
            },
            annotation: nonempty(&self.annotation),
            keywords: nonempty(&self.keywords),
            added_days: match int("added_days", &self.added_days)? {
                Some(n) if n > 0 => Some(n.min(100_000)),
                _ => None,
            },
            lib_rate_min: int("lib_rate_min", &self.lib_rate_min)?.filter(|n| *n > 0),
            folder: nonempty(&self.folder)
                .map(|f| f.trim_matches('/').to_owned())
                .filter(|f| !f.is_empty() && !f.split('/').any(|seg| seg == "..")),
            fulltext: nonempty(&self.fulltext),
            also_in: match int("also_in", &self.also_in)? {
                None | Some(0) => None,
                Some(n @ (1 | 2)) => Some(n),
                Some(_) => bail!("parameter also_in must be 1 or 2"),
            },
            ..Default::default()
        };
        let sort = match nonempty(&self.sort) {
            None => Sort::default(),
            Some(s) => match Sort::parse(&s) {
                Some(s) => s,
                None => bail!("unknown sort {s:?}"),
            },
        };
        let desc = match nonempty(&self.order).as_deref() {
            None | Some("asc") => false,
            Some("desc") => true,
            Some(o) => bail!("unknown order {o:?} (asc|desc)"),
        };
        let limit = match int("limit", &self.limit)? {
            None => DEFAULT_LIMIT,
            Some(n) if n >= 1 => (n as usize).min(MAX_LIMIT),
            Some(_) => bail!("limit must be >= 1"),
        };
        let after = match nonempty(&self.after) {
            None => None,
            Some(s) => Some(Cursor::decode(&s, sort)?),
        };
        Ok(Page { filter, sort, desc, after, limit })
    }
}

/// Keyset cursor: the sort-column values and id of the last row of the previous page.
#[derive(Debug, Clone, PartialEq)]
pub struct Cursor {
    pub values: Vec<Value>,
    pub id: i64,
}

impl Cursor {
    pub fn encode(&self) -> String {
        let mut arr: Vec<serde_json::Value> = self
            .values
            .iter()
            .map(|v| match v {
                Value::Null => serde_json::Value::Null,
                Value::Integer(i) => (*i).into(),
                Value::Real(f) => (*f).into(),
                Value::Text(s) => s.clone().into(),
                Value::Blob(_) => serde_json::Value::Null,
            })
            .collect();
        arr.push(self.id.into());
        let json = serde_json::to_vec(&arr).expect("cursor serializes");
        base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(json)
    }

    pub fn decode(s: &str, sort: Sort) -> Result<Cursor> {
        let bad = || anyhow::anyhow!("invalid 'after' cursor");
        let bytes = base64::engine::general_purpose::URL_SAFE_NO_PAD.decode(s).map_err(|_| bad())?;
        let arr: Vec<serde_json::Value> = serde_json::from_slice(&bytes).map_err(|_| bad())?;
        if arr.len() != sort.columns().len() + 1 {
            return Err(bad());
        }
        let (last, rest) = arr.split_last().ok_or_else(bad)?;
        let id = last.as_i64().ok_or_else(bad)?;
        let values = rest
            .iter()
            .map(|v| match v {
                serde_json::Value::Null => Ok(Value::Null),
                serde_json::Value::String(s) => Ok(Value::Text(s.clone())),
                serde_json::Value::Number(n) => n
                    .as_i64()
                    .map(Value::Integer)
                    .or_else(|| n.as_f64().map(Value::Real))
                    .ok_or_else(bad),
                _ => Err(bad()),
            })
            .collect::<Result<Vec<_>>>()?;
        Ok(Cursor { values, id })
    }
}

/// SQL fragment + parameters.
#[derive(Default)]
struct Sql {
    conds: Vec<String>,
    params: Vec<Value>,
}

impl Sql {
    fn cond(&mut self, sql: impl Into<String>, params: impl IntoIterator<Item = Value>) {
        self.conds.push(sql.into());
        self.params.extend(params);
    }

    fn where_clause(&self) -> String {
        if self.conds.is_empty() {
            String::new()
        } else {
            format!(" WHERE {}", self.conds.join(" AND "))
        }
    }
}

/// How set-like conditions (FTS needles, genre codes) are expressed.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Plan {
    /// Row predicates (LIKE on `*_lc`, correlated EXISTS): SQLite walks the sort index and
    /// stops after `limit` rows. Fast when many rows match.
    Scan,
    /// `id IN (subquery)` using `books_fts` / `book_genres`. Fast when few rows match.
    Set,
}

/// Time the Scan plan may take before falling back to the Set plan.
pub const SCAN_BUDGET: std::time::Duration = std::time::Duration::from_millis(15);

fn fts_usable(key: &str, fts_valid: bool) -> bool {
    fts_valid && key.chars().count() >= 3 && !key.contains(['%', '_', '\\'])
}

/// Substring match on a folded column, using the trigram FTS index when allowed.
fn text_cond(sql: &mut Sql, column: &str, needle: &str, fts_valid: bool, plan: Plan) {
    let key = search_key(needle);
    if key.is_empty() {
        return;
    }
    let in_fts = matches!(column, "title_lc" | "author_lc" | "series_lc");
    if plan == Plan::Set && in_fts && fts_usable(&key, fts_valid) {
        sql.cond(
            format!("b.id IN (SELECT rowid FROM books_fts WHERE {column} LIKE ?)"),
            [Value::Text(format!("%{key}%"))],
        );
    } else {
        sql.cond(format!("b.{column} LIKE ? ESCAPE '\\'"), [Value::Text(contains_pattern(&key))]);
    }
}

/// Whether the Scan and Set plans differ for this filter.
fn has_set_conds(f: &Filter, fts_valid: bool) -> bool {
    let fts = |o: &Option<String>| o.as_deref().is_some_and(|v| fts_usable(&search_key(v), fts_valid));
    let q_fts = fts_valid && f.q.as_deref().is_some_and(|q| q_words(q).iter().any(|w| is_fts_word(w)));
    f.genre_code.is_some() || q_fts || fts(&f.title) || fts(&f.author) || fts(&f.series)
}

/// Words of a "search everything" query: `searchKey(q)` split on whitespace.
pub fn q_words(q: &str) -> Vec<String> {
    search_key(q).split_whitespace().map(str::to_owned).collect()
}

/// Words of 3+ characters go to the trigram FTS index (docs/schema.md "Search everything").
fn is_fts_word(w: &str) -> bool {
    w.chars().count() >= 3
}

/// FTS5 query `"w1" AND "w2"` (each word double-quoted, inner `"` doubled).
pub fn fts_match_query(words: &[&str]) -> String {
    words.iter().map(|w| format!("\"{}\"", w.replace('"', "\"\""))).collect::<Vec<_>>().join(" AND ")
}

/// "Search everything" condition. Set plan: words >= 3 chars as one FTS5 MATCH, shorter words
/// via LIKE. Scan plan (and ftsValid != 1): every word via LIKE on the three columns.
fn q_cond(sql: &mut Sql, q: &str, fts_valid: bool, plan: Plan) {
    let words = q_words(q);
    let use_fts = fts_valid && plan == Plan::Set;
    let fts_words: Vec<&str> = words.iter().map(String::as_str).filter(|w| use_fts && is_fts_word(w)).collect();
    if !fts_words.is_empty() {
        sql.cond(
            "b.id IN (SELECT rowid FROM books_fts WHERE books_fts MATCH ?)",
            [Value::Text(fts_match_query(&fts_words))],
        );
    }
    for w in words.iter().filter(|w| !(use_fts && is_fts_word(w))) {
        let p = Value::Text(contains_pattern(w));
        sql.cond(
            "(b.title_lc LIKE ? ESCAPE '\\' OR b.author_lc LIKE ? ESCAPE '\\' OR b.series_lc LIKE ? ESCAPE '\\')",
            [p.clone(), p.clone(), p],
        );
    }
}

fn filter_sql(f: &Filter, fts_valid: bool, plan: Plan) -> Sql {
    let mut sql = Sql::default();
    if let Some(q) = &f.q {
        q_cond(&mut sql, q, fts_valid, plan);
    }
    if let Some(v) = &f.title {
        text_cond(&mut sql, "title_lc", v, fts_valid, plan);
    }
    if let Some(v) = &f.author {
        text_cond(&mut sql, "author_lc", v, fts_valid, plan);
    }
    if let Some(v) = &f.series {
        text_cond(&mut sql, "series_lc", v, fts_valid, plan);
    }
    if let Some(v) = &f.genre {
        // The genre column holds codes; also find codes by their translated names (desktop).
        let key = search_key(v);
        let codes = crate::genres::codes_matching(v);
        if !key.is_empty() {
            if codes.is_empty() {
                text_cond(&mut sql, "genre_lc", v, fts_valid, plan);
            } else {
                let marks = vec!["?"; codes.len()].join(",");
                let mut params = vec![Value::Text(contains_pattern(&key))];
                params.extend(codes.iter().map(|c| Value::Text((*c).to_owned())));
                sql.cond(
                    format!(
                        "(b.genre_lc LIKE ? ESCAPE '\\' OR b.id IN (SELECT book_id FROM book_genres WHERE genre IN ({marks})))"
                    ),
                    params,
                );
            }
        }
    }
    if let Some(v) = &f.language {
        text_cond(&mut sql, "language_lc", v, fts_valid, plan);
    }
    if let Some(v) = &f.lang {
        // The language and its other spellings ("es": sp, spa…, es-es), as the list folds them.
        let code = crate::languages::canonical(&search_key(v));
        let mut params = vec![Value::Text(code.clone())];
        params.extend(crate::languages::aliases(&code).iter().map(|a| Value::Text((*a).to_owned())));
        let marks = vec!["?"; params.len()].join(",");
        if code.len() == 2 && code.chars().all(|c| c.is_ascii_lowercase()) {
            params.push(Value::Text(format!("{code}-%")));
            params.push(Value::Text(format!("{code}\\_%")));
            sql.cond(
                format!("(b.language_lc IN ({marks}) OR b.language_lc LIKE ? ESCAPE '\\' OR b.language_lc LIKE ? ESCAPE '\\')"),
                params,
            );
        } else {
            sql.cond(format!("b.language_lc IN ({marks})"), params);
        }
    }
    if let Some(v) = &f.genre_code {
        // "cat:<category>" = every code of that category (e.g. all detectives and thrillers).
        let codes: Vec<String> = if v.starts_with("cat:") {
            crate::genres::category_codes(v).into_iter().map(str::to_owned).collect()
        } else {
            vec![v.clone()]
        };
        if codes.is_empty() {
            sql.cond("0", []);
        } else {
            let marks = vec!["?"; codes.len()].join(",");
            let cond = match plan {
                Plan::Set => format!("b.id IN (SELECT book_id FROM book_genres WHERE genre IN ({marks}))"),
                // Scalar subquery (not EXISTS) so SQLite keeps it as a per-row probe in index order.
                Plan::Scan => format!(
                    "(SELECT 1 FROM book_genres g WHERE g.book_id = b.id AND g.genre IN ({marks}) LIMIT 1) IS NOT NULL"
                ),
            };
            sql.cond(cond, codes.into_iter().map(Value::Text));
        }
    }
    // An author has few books: always the set form.
    if let Some(v) = f.author_id {
        sql.cond("b.id IN (SELECT book_id FROM book_authors WHERE author_id = ?)", [Value::Integer(v)]);
    }
    if let Some(v) = &f.series_exact {
        sql.cond("b.series_lc = ?", [Value::Text(search_key(v))]);
    }
    // Year 0/NULL means "unknown" and never matches a year range.
    if f.year_from.is_some() || f.year_to.is_some() {
        sql.cond("b.year_of_publication > 0", []);
    }
    if let Some(v) = f.year_from {
        sql.cond("b.year_of_publication >= ?", [Value::Integer(v)]);
    }
    if let Some(v) = f.year_to {
        sql.cond("b.year_of_publication <= ?", [Value::Integer(v)]);
    }
    // Added-year range on added_date ('YYYY-MM-DD'); NULL/'' never matches a range.
    if f.added_from.is_some() || f.added_to.is_some() {
        let from = f.added_from.unwrap_or(0).clamp(0, 9999);
        sql.cond("b.added_date >= ?", [Value::Text(format!("{from:04}-01-01"))]);
    }
    if let Some(v) = f.added_to {
        sql.cond("b.added_date <= ?", [Value::Text(format!("{:04}-12-31", v.clamp(0, 9999)))]);
    }
    // User data (keyed by book_key; idx_books_book_key).
    match f.read {
        Some(true) => sql.cond("b.book_key IN (SELECT book_key FROM user_books WHERE read = 1)", []),
        Some(false) => sql.cond("b.book_key NOT IN (SELECT book_key FROM user_books WHERE read = 1)", []),
        None => {}
    }
    if let Some(v) = f.rating_min {
        sql.cond("b.book_key IN (SELECT book_key FROM user_books WHERE rating >= ? AND rating > 0)", [Value::Integer(v)]);
    }
    if let Some(v) = f.group {
        sql.cond("b.book_key IN (SELECT book_key FROM user_group_books WHERE group_id = ?)", [Value::Integer(v)]);
    }
    if f.opened {
        sql.cond("b.book_key IN (SELECT book_key FROM user_books WHERE opened_at IS NOT NULL)", []);
    }
    if f.hide_dups {
        sql.cond("b.duplicate_of IS NULL", []);
    }
    // Annotation / keywords: no index (long text, rarely used); fold() = searchKey, as in the desktop.
    for (column, needle) in [("annotation", &f.annotation), ("keywords", &f.keywords)] {
        if let Some(key) = needle.as_deref().map(search_key).filter(|k| !k.is_empty()) {
            sql.cond(format!("fold(b.{column}) LIKE ? ESCAPE '\\'"), [Value::Text(contains_pattern(&key))]);
        }
    }
    if let Some(days) = f.added_days {
        sql.cond("b.added_date >= date('now', ?)", [Value::Text(format!("-{days} days"))]);
    }
    if let Some(v) = f.lib_rate_min {
        sql.cond("b.lib_rate >= ?", [Value::Integer(v)]);
    }
    // archive_path is relative to the library root: a range on the UNIQUE(archive_path, ...) index.
    if let Some(folder) = &f.folder {
        sql.cond(
            "b.archive_path >= ? AND b.archive_path < ?",
            [Value::Text(format!("{folder}/")), Value::Text(format!("{folder}0"))], // '0' follows '/'
        );
    }
    if let Some(keys) = &f.only_keys {
        let json = Value::Text(serde_json::to_string(keys.as_ref()).unwrap_or_else(|_| "[]".into()));
        // A file of another format (format_of row) stands for its primary book.
        sql.cond(
            "(b.book_key IN (SELECT value FROM json_each(?)) OR b.id IN (SELECT format_of FROM books \
             WHERE format_of IS NOT NULL AND book_key IN (SELECT value FROM json_each(?))))",
            [json.clone(), json],
        );
    }
    if let Some(ids) = &f.only_ids {
        sql.cond("b.id IN (SELECT value FROM json_each(?))", [Value::Text(serde_json::to_string(ids.as_ref()).unwrap_or_default())]);
    }
    if let Some(ids) = &f.exclude_ids {
        sql.cond("b.id NOT IN (SELECT value FROM json_each(?))", [Value::Text(serde_json::to_string(ids.as_ref()).unwrap_or_default())]);
    }
    if f.impossible {
        sql.cond("0", []);
    }
    // docs/schema.md "Format filter". `fmt` is [a-z0-9]+, so no LIKE escaping is needed.
    if let Some(fmt) = &f.format {
        sql.cond(
            "(b.format = ? OR ',' || b.formats || ',' LIKE ?)",
            [Value::Text(fmt.clone()), Value::Text(format!("%,{fmt},%"))],
        );
    }
    sql
}

/// Default for [`Hidden::load`]: up to this many `format_of` rows are skipped in Rust.
pub const SKIP_MAX: usize = 1000;
static SKIP_LIMIT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(SKIP_MAX);

/// Test hook: change the [`SKIP_MAX`] threshold.
#[doc(hidden)]
pub fn set_skip_limit(n: usize) {
    SKIP_LIMIT.store(n, std::sync::atomic::Ordering::Relaxed);
}

/// Rows that are another format of a book (`format_of IS NOT NULL`) are never shown as books
/// (docs/schema.md "Multi-format books"). How a query hides them, like the desktop app:
///
/// * `None` — there are none (e.g. an INPX library): nothing to do, zero cost.
/// * `Skip` — a small set (read from the partial index `idx_books_format_of`): page queries
///   fetch that many more rows and drop these ids; counts subtract them. Both cost next to nothing.
/// * `Filter` — a large set: a `b.format_of IS NULL` row predicate (about +10% on a full sort;
///   a `NOT IN (subquery)` probe was measured at about +50%).
pub enum Hidden {
    None,
    Skip(std::collections::HashSet<i64>),
    Filter,
}

pub const HIDDEN_FILTER: &str = "b.format_of IS NULL";

impl Hidden {
    pub fn load(conn: &Connection) -> rusqlite::Result<Hidden> {
        let limit = SKIP_LIMIT.load(std::sync::atomic::Ordering::Relaxed);
        let mut stmt = conn.prepare_cached("SELECT id FROM books WHERE format_of IS NOT NULL LIMIT ?1")?;
        let ids = stmt
            .query_map([limit as i64 + 1], |r| r.get::<_, i64>(0))?
            .collect::<rusqlite::Result<std::collections::HashSet<i64>>>()?;
        Ok(if ids.is_empty() {
            Hidden::None
        } else if ids.len() > limit {
            Hidden::Filter
        } else {
            Hidden::Skip(ids)
        })
    }

    fn is_hidden(&self, id: i64) -> bool {
        matches!(self, Hidden::Skip(ids) if ids.contains(&id))
    }

    fn extra_rows(&self) -> usize {
        match self {
            Hidden::Skip(ids) => ids.len(),
            _ => 0,
        }
    }
}

/// "Row comes strictly after the cursor" under SQLite ordering (NULLs first in ASC, last in
/// DESC). Built recursively so NULL sort keys paginate exactly like ORDER BY.
fn keyset_cond(cols: &[&str], values: &[Value], id: i64, desc: bool, params: &mut Vec<Value>) -> String {
    let Some((col, rest_cols)) = cols.split_first() else {
        params.push(Value::Integer(id));
        return if desc { "b.id < ?".into() } else { "b.id > ?".into() };
    };
    let (val, rest_vals) = values.split_first().expect("cursor arity checked");
    let col = format!("b.{col}");
    let is_null = matches!(val, Value::Null);
    match (desc, is_null) {
        (false, true) => {
            let rest = keyset_cond(rest_cols, rest_vals, id, desc, params);
            format!("({col} IS NOT NULL OR ({col} IS NULL AND {rest}))")
        }
        (false, false) => {
            // The leading `>=` lets SQLite seek in the index.
            params.extend([val.clone(), val.clone(), val.clone()]);
            let rest = keyset_cond(rest_cols, rest_vals, id, desc, params);
            format!("({col} >= ? AND ({col} > ? OR ({col} = ? AND {rest})))")
        }
        (true, true) => {
            let rest = keyset_cond(rest_cols, rest_vals, id, desc, params);
            format!("({col} IS NULL AND {rest})")
        }
        (true, false) => {
            params.push(val.clone());
            params.push(val.clone());
            let rest = keyset_cond(rest_cols, rest_vals, id, desc, params);
            format!("({col} < ? OR {col} IS NULL OR ({col} = ? AND {rest}))")
        }
    }
}

fn order_by(sort: Sort, desc: bool) -> String {
    let dir = if desc { " DESC" } else { "" };
    let mut parts: Vec<String> = sort.columns().iter().map(|c| format!("b.{c}{dir}")).collect();
    parts.push(format!("b.id{dir}"));
    parts.join(", ")
}

#[derive(Debug, Clone, Serialize)]
pub struct BookRow {
    pub id: i64,
    pub title: String,
    pub author: Option<String>,
    pub genre: Option<String>,
    pub series: Option<String>,
    pub series_number: Option<i64>,
    pub year: Option<i64>,
    pub year_added: Option<i64>,
    pub language: Option<String>,
    pub size: Option<i64>,
    pub lib_date: Option<String>,
    pub duplicate_of: Option<i64>,
    /// Format of this row's file: `fb2` | `epub` | `pdf` | ... (docs/schema.md "Formats").
    pub format: String,
    /// All formats of the book in preference order (`[format]` for single-file books).
    pub formats: Vec<String>,
    /// Number of pages (pdf/djvu) when known.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub page_count: Option<i64>,
    /// 'YYYY-MM-DD' the book appeared in the library.
    pub added_date: Option<String>,
    /// Librusec rating 1..5 (None = no rating).
    pub lib_rate: Option<i64>,
}

pub const BOOK_COLUMNS: &str = "b.id, b.title, b.author, b.genre, b.series, b.series_number, \
    b.year_of_publication, b.year_added_to_library, b.language, b.book_size, b.lib_date, b.duplicate_of, \
    b.format, b.added_date, b.lib_rate, b.formats, b.page_count";

pub fn book_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<BookRow> {
    let zero_none = |v: Option<i64>| v.filter(|n| *n != 0);
    let format = r.get::<_, Option<String>>(12)?.filter(|f| !f.is_empty()).unwrap_or_else(|| "fb2".into());
    let formats = crate::formats::list(&format, r.get::<_, Option<String>>(15)?.as_deref());
    Ok(BookRow {
        id: r.get(0)?,
        title: r.get(1)?,
        author: r.get(2)?,
        genre: r.get(3)?,
        series: r.get(4)?,
        series_number: zero_none(r.get(5)?),
        year: zero_none(r.get(6)?),
        year_added: zero_none(r.get(7)?),
        language: r.get(8)?,
        size: r.get(9)?,
        lib_date: r.get(10)?,
        duplicate_of: r.get(11)?,
        format,
        formats,
        page_count: zero_none(r.get(16)?).filter(|n| *n > 0),
        added_date: r.get::<_, Option<String>>(13)?.filter(|d| !d.is_empty()),
        lib_rate: zero_none(r.get(14)?).filter(|n| *n > 0),
    })
}

pub const BOOK_COLUMN_COUNT: usize = 17;

#[derive(Debug, Clone, Serialize)]
pub struct BookPage {
    pub books: Vec<BookRow>,
    /// Cursor for the next page (`after=`), `None` on the last page.
    pub next: Option<String>,
    /// Total matching rows (only computed when requested).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub total: Option<i64>,
}

fn to_owned_value(v: ValueRef<'_>) -> Value {
    match v {
        ValueRef::Null => Value::Null,
        ValueRef::Integer(i) => Value::Integer(i),
        ValueRef::Real(f) => Value::Real(f),
        ValueRef::Text(t) => Value::Text(String::from_utf8_lossy(t).into_owned()),
        ValueRef::Blob(b) => Value::Blob(b.to_vec()),
    }
}

fn is_interrupt(e: &rusqlite::Error) -> bool {
    matches!(e, rusqlite::Error::SqliteFailure(err, _) if err.code == rusqlite::ErrorCode::OperationInterrupted)
}

/// Run a page query. `with_total` adds a COUNT(*) of all matching rows.
///
/// When the filter has FTS/genre conditions, the index-ordered Scan plan is tried first under
/// [`SCAN_BUDGET`]; if it runs out (few matches), the Set plan is used instead. Both plans
/// return identical rows.
pub fn query_books(conn: &Connection, page: &Page, fts_valid: bool, with_total: bool) -> Result<BookPage> {
    let hidden = Hidden::load(conn)?;
    let mut result = if has_set_conds(&page.filter, fts_valid) {
        let deadline = std::time::Instant::now() + SCAN_BUDGET;
        conn.progress_handler(1000, Some(move || std::time::Instant::now() > deadline));
        let first = run_page(conn, page, fts_valid, Plan::Scan, &hidden);
        conn.progress_handler(0, None::<fn() -> bool>);
        match first {
            Err(e) if is_interrupt(&e) => run_page(conn, page, fts_valid, Plan::Set, &hidden)?,
            other => other?,
        }
    } else {
        run_page(conn, page, fts_valid, Plan::Scan, &hidden)?
    };
    if with_total {
        result.total = Some(count_with(conn, &page.filter, fts_valid, &hidden)?);
    }
    Ok(result)
}

/// COUNT(*) of all books matching the filter (Set plan: cost proportional to matches).
pub fn count_books(conn: &Connection, filter: &Filter, fts_valid: bool) -> Result<i64> {
    count_with(conn, filter, fts_valid, &Hidden::load(conn)?)
}

fn count_with(conn: &Connection, filter: &Filter, fts_valid: bool, hidden: &Hidden) -> Result<i64> {
    let mut sql = filter_sql(filter, fts_valid, Plan::Set);
    let count = |sql: &Sql| -> rusqlite::Result<i64> {
        let text = format!("SELECT count(*) FROM books b{}", sql.where_clause());
        conn.query_row(&text, params_from_iter(sql.params.iter()), |r| r.get(0))
    };
    let hidden_set = "b.id IN (SELECT id FROM books WHERE format_of IS NOT NULL)";
    Ok(match hidden {
        Hidden::None => count(&sql)?,
        // No filter: SQLite's fast whole-table count minus the (indexed) hidden rows.
        _ if sql.conds.is_empty() => {
            let mut h = Sql::default();
            h.cond(hidden_set, []);
            count(&sql)? - count(&h)?
        }
        Hidden::Filter => {
            sql.cond(HIDDEN_FILTER, []);
            count(&sql)?
        }
        // Matching rows minus the matching hidden ones. CROSS JOIN makes SQLite walk the small
        // hidden set (partial index) and test each of its rows with the Scan plan's row
        // predicates (same semantics), instead of building the filter's (large) sets.
        Hidden::Skip(_) => {
            let all = count(&sql)?;
            let mut h = filter_sql(filter, fts_valid, Plan::Scan);
            h.cond("h.format_of IS NOT NULL AND b.id = h.id", []);
            let text = format!("SELECT count(*) FROM books h CROSS JOIN books b{}", h.where_clause());
            all - conn.query_row(&text, params_from_iter(h.params.iter()), |r| r.get::<_, i64>(0))?
        }
    })
}

fn run_page(conn: &Connection, page: &Page, fts_valid: bool, plan: Plan, hidden: &Hidden) -> rusqlite::Result<BookPage> {
    let mut sql = filter_sql(&page.filter, fts_valid, plan);
    if matches!(hidden, Hidden::Filter) {
        sql.cond(HIDDEN_FILTER, []);
    }
    if let Some(c) = &page.after {
        let mut p = Vec::new();
        let cond = keyset_cond(page.sort.columns(), &c.values, c.id, page.desc, &mut p);
        sql.cond(cond, p);
    }
    let sort_cols: String = page.sort.columns().iter().map(|c| format!(", b.{c}")).collect();
    // Skipped hidden rows are replaced by up to that many more rows.
    let text = format!(
        "SELECT {BOOK_COLUMNS}{sort_cols} FROM books b{} ORDER BY {} LIMIT {}",
        sql.where_clause(),
        order_by(page.sort, page.desc),
        page.limit + 1 + hidden.extra_rows()
    );
    let mut stmt = conn.prepare_cached(&text)?;
    let mut rows = stmt.query(params_from_iter(sql.params.iter()))?;
    let mut books = Vec::with_capacity(page.limit);
    let mut last_keys: Vec<Value> = Vec::new();
    let mut has_more = false;
    while let Some(row) = rows.next()? {
        if hidden.is_hidden(row.get(0)?) {
            continue;
        }
        if books.len() == page.limit {
            has_more = true;
            break;
        }
        books.push(book_row(row)?);
        last_keys = (0..page.sort.columns().len())
            .map(|i| row.get_ref(BOOK_COLUMN_COUNT + i).map(to_owned_value))
            .collect::<rusqlite::Result<_>>()?;
    }
    let next = if has_more {
        books.last().map(|b| Cursor { values: last_keys, id: b.id }.encode())
    } else {
        None
    };
    Ok(BookPage { books, next, total: None })
}

/// Test hook: run one specific plan.
#[doc(hidden)]
pub fn query_books_with_plan(conn: &Connection, page: &Page, fts_valid: bool, plan: Plan) -> Result<BookPage> {
    Ok(run_page(conn, page, fts_valid, plan, &Hidden::load(conn)?)?)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cursor_roundtrip() {
        let c = Cursor { values: vec![Value::Text("лем".into()), Value::Null], id: 42 };
        let s = c.encode();
        assert_eq!(Cursor::decode(&s, Sort::Author).unwrap(), c);
        assert!(Cursor::decode(&s, Sort::Genre).is_err());
        assert!(Cursor::decode("!!!", Sort::Author).is_err());
    }

    #[test]
    fn fts_query_quotes_words() {
        assert_eq!(fts_match_query(&["пуш", "евг"]), "\"пуш\" AND \"евг\"");
        assert_eq!(fts_match_query(&["a\"b"]), "\"a\"\"b\"");
        assert_eq!(q_words("  Пушкин\tЁЖ  "), vec!["пушкин", "еж"]);
    }
}
