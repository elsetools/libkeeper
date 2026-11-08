//! JSON API, downloads and /health.

use std::path::PathBuf;

use axum::body::{Body, Bytes};
use axum::extract::{Path, Query, State};
use axum::http::{header, HeaderValue, StatusCode};
use axum::response::{IntoResponse, Response};
use axum::Json;
use rusqlite::{Connection, OptionalExtension};
use serde::{Deserialize, Serialize};

use crate::error::{AppError, AppResult};
use crate::facets::{self, AuthorItem, Count, SeriesItem};
use crate::genres;
use crate::i18n::Lang;
use crate::library::{self, ZipItem, ENTRY_SEPARATOR};
use crate::query::{self, BookPage, BookParams, BookRow};
use crate::update::{StartError, UpdateOptions, UpdateStatus};
use crate::AppState;

/// Maximum number of books in one "download selected" zip.
pub const MAX_SELECTED: usize = 100;

pub async fn health(State(state): State<AppState>) -> AppResult<Json<serde_json::Value>> {
    let books: i64 = state.pool.run(|c| Ok(c.query_row("SELECT count(*) FROM books", [], |r| r.get(0))?)).await?;
    Ok(Json(serde_json::json!({
        "status": "ok",
        "books": books,
        "schemaVersion": crate::db::SUPPORTED_SCHEMA_VERSION.parse::<i64>().unwrap_or(0),
    })))
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct TotalParam {
    pub total: Option<String>,
}

pub async fn fetch_page(state: &AppState, params: &BookParams, with_total: bool) -> AppResult<BookPage> {
    let page = params.to_page().map_err(AppError::bad_request)?;
    Ok(state
        .pool
        .run(move |c| {
            let fts = crate::db::fts_valid(c)?;
            query::query_books(c, &page, fts, with_total)
        })
        .await?)
}

pub async fn books(
    State(state): State<AppState>,
    Query(params): Query<BookParams>,
    Query(total): Query<TotalParam>,
) -> AppResult<Json<BookPage>> {
    let with_total = matches!(total.total.as_deref(), Some("1" | "true"));
    Ok(Json(fetch_page(&state, &params, with_total).await?))
}

#[derive(Debug, Clone, Serialize)]
pub struct AuthorRef {
    pub id: i64,
    pub name: String,
}

/// User data from the desktop app (`user_books`), read-only here.
#[derive(Debug, Clone, Default, Serialize)]
pub struct UserData {
    /// 0 = none, 1..5.
    pub rating: i64,
    pub read: bool,
    pub read_date: Option<String>,
    pub review: Option<String>,
}

#[derive(Debug, Clone, Serialize)]
pub struct GroupRef {
    pub id: i64,
    pub name: String,
}

#[derive(Debug, Clone, Serialize)]
pub struct BookDetail {
    #[serde(flatten)]
    pub row: BookRow,
    pub annotation: Option<String>,
    pub keywords: Option<String>,
    pub doc_id: Option<String>,
    pub lib_id: Option<String>,
    /// Librusec page (`http://lib.rus.ec/b/<lib_id>`) when `lib_id` is set.
    pub librusec_url: Option<String>,
    pub book_key: String,
    /// Location relative to the library root, nested members joined with " / ".
    pub location: String,
    pub authors: Vec<AuthorRef>,
    pub genres: Vec<String>,
    /// `null` when the user has no rating/read mark/review for this book.
    pub user: Option<UserData>,
    /// User groups containing this book.
    pub groups: Vec<GroupRef>,
    pub cover_url: String,
}

pub struct BookFile {
    pub archive_path: String,
    pub entry_path: String,
}

/// Librusec link for a `lib_id` (percent-encoded; normally digits only).
pub fn librusec_url(lib_id: &str) -> Option<String> {
    let id = lib_id.trim();
    if id.is_empty() {
        return None;
    }
    let enc = percent_encoding::utf8_percent_encode(id, percent_encoding::NON_ALPHANUMERIC);
    Some(format!("http://lib.rus.ec/b/{enc}"))
}

/// Archive path for display: relative to the library root.
fn relative_location(archive_path: &str, lib: &str) -> String {
    if !archive_path.starts_with('/') {
        return archive_path.to_owned();
    }
    archive_path
        .strip_prefix(lib)
        .map(|s| s.trim_start_matches('/'))
        .unwrap_or_else(|| archive_path.rsplit('/').next().unwrap_or(archive_path))
        .to_owned()
}

pub fn user_data(conn: &Connection, book_key: &str) -> anyhow::Result<(Option<UserData>, Vec<GroupRef>)> {
    let user = conn
        .prepare_cached("SELECT rating, read, read_date, review FROM user_books WHERE book_key = ?1")?
        .query_row([book_key], |r| {
            Ok(UserData {
                rating: r.get::<_, Option<i64>>(0)?.unwrap_or(0).clamp(0, 5),
                read: r.get::<_, Option<i64>>(1)?.unwrap_or(0) == 1,
                read_date: r.get::<_, Option<String>>(2)?.filter(|s| !s.is_empty()),
                review: r.get::<_, Option<String>>(3)?.filter(|s| !s.trim().is_empty()),
            })
        })
        .optional()?
        .filter(|u| u.rating > 0 || u.read || u.review.is_some());
    let mut stmt = conn.prepare_cached(
        "SELECT g.id, g.name FROM user_group_books gb JOIN user_groups g ON g.id = gb.group_id \
         WHERE gb.book_key = ?1 ORDER BY g.builtin DESC, g.name, g.id",
    )?;
    let groups = stmt
        .query_map([book_key], |r| Ok(GroupRef { id: r.get(0)?, name: r.get(1)? }))?
        .collect::<rusqlite::Result<Vec<_>>>()?;
    Ok((user, groups))
}

pub fn load_detail(conn: &Connection, id: i64) -> anyhow::Result<Option<(BookDetail, BookFile)>> {
    let sql = format!(
        "SELECT {}, b.annotation, b.keywords, b.doc_id, b.lib_id, b.archive_path, b.entry_path, b.book_key \
         FROM books b WHERE b.id = ?1",
        query::BOOK_COLUMNS
    );
    const N: usize = query::BOOK_COLUMN_COUNT;
    let found = conn
        .query_row(&sql, [id], |r| {
            let row = query::book_row(r)?;
            Ok((
                row,
                r.get::<_, Option<String>>(N)?,
                r.get::<_, Option<String>>(N + 1)?,
                r.get::<_, Option<String>>(N + 2)?,
                r.get::<_, Option<String>>(N + 3)?.filter(|s| !s.trim().is_empty()),
                r.get::<_, String>(N + 4)?,
                r.get::<_, Option<String>>(N + 5)?.unwrap_or_default(),
                r.get::<_, Option<String>>(N + 6)?.unwrap_or_default(),
            ))
        })
        .optional()?;
    let Some((row, annotation, keywords, doc_id, lib_id, archive_path, entry_path, book_key)) = found else {
        return Ok(None);
    };
    let mut stmt = conn.prepare_cached(
        "SELECT a.id, a.name FROM book_authors ba JOIN authors a ON a.id = ba.author_id \
         WHERE ba.book_id = ?1 ORDER BY ba.position",
    )?;
    let authors = stmt
        .query_map([id], |r| Ok(AuthorRef { id: r.get(0)?, name: r.get(1)? }))?
        .collect::<rusqlite::Result<Vec<_>>>()?;
    let mut stmt = conn.prepare_cached("SELECT genre FROM book_genres WHERE book_id = ?1 ORDER BY genre")?;
    let genres = stmt.query_map([id], |r| r.get(0))?.collect::<rusqlite::Result<Vec<String>>>()?;
    let lib = crate::db::setting(conn, "absoluteLibraryPath")?.unwrap_or_default();
    let mut location = relative_location(&archive_path, &lib);
    for seg in entry_path.split(ENTRY_SEPARATOR).filter(|s| !s.is_empty()) {
        location.push_str(" / ");
        location.push_str(seg);
    }
    let (user, groups) = if book_key.is_empty() { (None, Vec::new()) } else { user_data(conn, &book_key)? };
    Ok(Some((
        BookDetail {
            librusec_url: lib_id.as_deref().and_then(librusec_url),
            cover_url: format!("/books/{}/cover", row.id),
            row,
            annotation,
            keywords,
            doc_id,
            lib_id,
            book_key,
            location,
            authors,
            genres,
            user,
            groups,
        },
        BookFile { archive_path, entry_path },
    )))
}

pub async fn book(State(state): State<AppState>, Path(id): Path<i64>) -> AppResult<Json<BookDetail>> {
    let d = state.pool.run(move |c| load_detail(c, id)).await?;
    d.map(|(d, _)| Json(d)).ok_or_else(AppError::not_found)
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct DownloadParams {
    pub format: Option<String>,
}

/// What is needed to read one book file.
struct BookMeta {
    author: Option<String>,
    title: String,
    file: BookFile,
    format: String,
    size: Option<i64>,
    lib: Option<String>,
}

impl BookMeta {
    fn is_epub(&self) -> bool {
        self.format == "epub"
    }
}

async fn book_meta(state: &AppState, id: i64) -> AppResult<BookMeta> {
    state
        .pool
        .run(move |c| {
            let lib = crate::db::setting(c, "absoluteLibraryPath")?;
            let sql = "SELECT b.author, b.title, b.archive_path, b.entry_path, b.format, b.book_size \
                       FROM books b WHERE b.id = ?1";
            Ok(c.query_row(sql, [id], |r| {
                Ok(BookMeta {
                    author: r.get(0)?,
                    title: r.get(1)?,
                    file: BookFile { archive_path: r.get(2)?, entry_path: r.get::<_, Option<String>>(3)?.unwrap_or_default() },
                    format: r.get::<_, Option<String>>(4)?.filter(|f| !f.is_empty()).unwrap_or_else(|| "fb2".into()),
                    size: r.get(5)?,
                    lib: lib.clone(),
                })
            })
            .optional()?)
        })
        .await?
        .ok_or_else(AppError::not_found)
}

/// Read the book file (path safety enforced).
async fn read_file(state: &AppState, meta: &BookMeta) -> AppResult<Vec<u8>> {
    let mount = state.config.library_root.clone();
    let lib = meta.lib.clone().map(PathBuf::from);
    let archive_path = meta.file.archive_path.clone();
    let entry_path = meta.file.entry_path.clone();
    Ok(tokio::task::spawn_blocking(move || {
        let path = library::resolve_archive(&archive_path, lib.as_deref(), mount.as_deref())?;
        library::read_book(&path, &entry_path)
    })
    .await
    .map_err(|e| anyhow::anyhow!("read task failed: {e}"))??)
}

struct Loaded {
    name: String,
    data: Vec<u8>,
    epub: bool,
}

impl Loaded {
    fn file_name(&self) -> String {
        format!("{}.{}", self.name, if self.epub { "epub" } else { "fb2" })
    }
}

/// Load the book file bytes of one book (path safety enforced).
async fn load_book(state: &AppState, id: i64) -> AppResult<Loaded> {
    let meta = book_meta(state, id).await?;
    let data = read_file(state, &meta).await?;
    let name = library::download_basename(meta.author.as_deref(), &meta.title, id);
    Ok(Loaded { name, data, epub: meta.is_epub() })
}

fn content_disposition(filename: &str, fallback: &str) -> HeaderValue {
    let encoded = percent_encoding::utf8_percent_encode(filename, percent_encoding::NON_ALPHANUMERIC);
    let v = format!("attachment; filename=\"{fallback}\"; filename*=UTF-8''{encoded}");
    HeaderValue::from_str(&v).unwrap_or_else(|_| HeaderValue::from_static("attachment"))
}

pub const FB2_MIME: &str = "application/x-fictionbook+xml";
pub const EPUB_MIME: &str = "application/epub+zip";

fn file_response(data: Vec<u8>, mime: &'static str, filename: &str, fallback: &str) -> Response {
    let len = data.len();
    let mut resp = Response::new(Body::from(Bytes::from(data)));
    let h = resp.headers_mut();
    h.insert(header::CONTENT_TYPE, HeaderValue::from_static(mime));
    h.insert(header::CONTENT_LENGTH, HeaderValue::from(len));
    h.insert(header::CONTENT_DISPOSITION, content_disposition(filename, fallback));
    h.insert(header::CACHE_CONTROL, HeaderValue::from_static("private, max-age=3600"));
    resp
}

/// `GET /api/books/{id}/download[?format=fb2|zip|epub]`. Without `format` the book's own file
/// is sent (`.fb2` or `.epub`); `zip` (`.fb2.zip`) exists only for FB2 books.
pub async fn download(
    State(state): State<AppState>,
    Path(id): Path<i64>,
    Query(p): Query<DownloadParams>,
) -> AppResult<Response> {
    let book = load_book(&state, id).await?;
    match (p.format.as_deref().unwrap_or(""), book.epub) {
        ("" | "epub", true) => {
            let name = book.file_name();
            Ok(file_response(book.data, EPUB_MIME, &name, &format!("{id}.epub")))
        }
        ("" | "fb2", false) => {
            let name = book.file_name();
            Ok(file_response(book.data, FB2_MIME, &name, &format!("{id}.fb2")))
        }
        ("zip" | "fb2.zip", false) => {
            let inner = book.file_name();
            let zip = tokio::task::spawn_blocking(move || library::build_zip(&[ZipItem { name: inner, data: book.data }]))
                .await
                .map_err(|e| anyhow::anyhow!("zip task failed: {e}"))??;
            Ok(file_response(zip, "application/zip", &format!("{}.fb2.zip", book.name), &format!("{id}.fb2.zip")))
        }
        (other, true) => Err(AppError::bad_request(format!("unknown format {other:?} for an EPUB book (epub)"))),
        (other, false) => Err(AppError::bad_request(format!("unknown format {other:?} (fb2|zip)"))),
    }
}

/// `GET /books/{id}/cover` (also `/api/books/{id}/cover`): the cover image from the FB2
/// `<coverpage>` or the EPUB cover item; 404 when there is none.
pub async fn cover(
    State(state): State<AppState>,
    Path(id): Path<i64>,
    headers: axum::http::HeaderMap,
) -> AppResult<Response> {
    let meta = book_meta(&state, id).await?;
    let etag = format!("\"cover-{id}-{}-{}\"", meta.size.unwrap_or(0), meta.format);
    let cache = HeaderValue::from_static("private, max-age=86400");
    let etag_value = HeaderValue::from_str(&etag).unwrap_or_else(|_| HeaderValue::from_static("\"cover\""));
    let matches = headers
        .get(header::IF_NONE_MATCH)
        .and_then(|v| v.to_str().ok())
        .is_some_and(|v| v.split(',').map(str::trim).any(|t| t == "*" || t.trim_start_matches("W/") == etag));
    if matches {
        let mut r = StatusCode::NOT_MODIFIED.into_response();
        r.headers_mut().insert(header::ETAG, etag_value);
        r.headers_mut().insert(header::CACHE_CONTROL, cache);
        return Ok(r);
    }
    let data = read_file(&state, &meta).await?;
    let format = meta.format.clone();
    let found = tokio::task::spawn_blocking(move || crate::cover::extract(&data, &format))
        .await
        .map_err(|e| anyhow::anyhow!("cover task failed: {e}"))??;
    let Some(c) = found else { return Err(AppError::new(StatusCode::NOT_FOUND, "no cover")) };
    let len = c.data.len();
    let mut resp = Response::new(Body::from(Bytes::from(c.data)));
    let h = resp.headers_mut();
    h.insert(header::CONTENT_TYPE, HeaderValue::from_static(c.mime));
    h.insert(header::CONTENT_LENGTH, HeaderValue::from(len));
    h.insert(header::CACHE_CONTROL, cache);
    h.insert(header::ETAG, etag_value);
    Ok(resp)
}

/// Parse `ids=1&ids=2` (or `ids=1,2`) from a form body or query string.
pub fn parse_ids(body: &[u8]) -> Result<Vec<i64>, AppError> {
    let mut ids = Vec::new();
    for (k, v) in form_urlencoded::parse(body) {
        if k == "ids" || k == "id" {
            for part in v.split(',').map(str::trim).filter(|s| !s.is_empty()) {
                ids.push(part.parse::<i64>().map_err(|_| AppError::bad_request("ids must be integers"))?);
            }
        }
    }
    ids.dedup();
    Ok(ids)
}

/// POST /api/download with `ids=..` → one zip with all selected books.
pub async fn download_many(State(state): State<AppState>, body: Bytes) -> AppResult<Response> {
    let ids = parse_ids(&body)?;
    if ids.is_empty() {
        return Err(AppError::bad_request("no books selected"));
    }
    if ids.len() > MAX_SELECTED {
        return Err(AppError::bad_request(format!("too many books selected (max {MAX_SELECTED})")));
    }
    let mut items = Vec::new();
    let mut errors = Vec::new();
    for id in ids {
        match load_book(&state, id).await {
            Ok(b) => items.push(ZipItem { name: b.file_name(), data: b.data }),
            Err(e) => errors.push(format!("book {id}: {}", e.message)),
        }
    }
    if items.is_empty() {
        return Err(AppError::new(StatusCode::NOT_FOUND, errors.join("; ")));
    }
    if !errors.is_empty() {
        items.push(ZipItem { name: "errors.txt".into(), data: errors.join("\n").into_bytes() });
    }
    let zip = tokio::task::spawn_blocking(move || library::build_zip(&items))
        .await
        .map_err(|e| anyhow::anyhow!("zip task failed: {e}"))??;
    Ok(file_response(zip, "application/zip", "books.zip", "books.zip"))
}

#[derive(Debug, Clone, Serialize)]
pub struct GenreCount {
    pub code: String,
    /// Translated name (the code itself if unknown).
    pub name: String,
    /// Translated category, `null` for unknown codes.
    pub category: Option<&'static str>,
    pub count: i64,
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct LangParam {
    pub lang: Option<String>,
}

/// `?lang=en|ru|be`, else cookie / Accept-Language.
fn request_lang(p: &LangParam, headers: &axum::http::HeaderMap) -> Lang {
    p.lang.as_deref().and_then(Lang::from_code).unwrap_or_else(|| Lang::from_headers(headers))
}

pub async fn genres(
    State(state): State<AppState>,
    headers: axum::http::HeaderMap,
    Query(p): Query<LangParam>,
) -> AppResult<Json<Vec<GenreCount>>> {
    let lang = request_lang(&p, &headers);
    let cache = state.facets.clone();
    let f = state.pool.run(move |c| cache.get_or_load(c)).await?;
    Ok(Json(
        f.genres
            .iter()
            .map(|g| GenreCount {
                code: g.value.clone(),
                name: genres::display(&g.value, lang),
                category: genres::category(&g.value, lang),
                count: g.count,
            })
            .collect(),
    ))
}

pub async fn languages(State(state): State<AppState>) -> AppResult<Json<Vec<Count>>> {
    let cache = state.facets.clone();
    let f = state.pool.run(move |c| cache.get_or_load(c)).await?;
    Ok(Json(f.languages.clone()))
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct PrefixParams {
    pub prefix: Option<String>,
    pub limit: Option<usize>,
}

pub async fn authors(State(state): State<AppState>, Query(p): Query<PrefixParams>) -> AppResult<Json<Vec<AuthorItem>>> {
    let prefix = p.prefix.unwrap_or_default();
    let limit = p.limit.unwrap_or(50).clamp(1, 500);
    Ok(Json(state.pool.run(move |c| facets::authors_by_prefix(c, &prefix, limit)).await?))
}

pub async fn series(State(state): State<AppState>, Query(p): Query<PrefixParams>) -> AppResult<Json<Vec<SeriesItem>>> {
    let prefix = p.prefix.unwrap_or_default();
    let limit = p.limit.unwrap_or(50).clamp(1, 500);
    Ok(Json(state.pool.run(move |c| facets::series_by_prefix(c, &prefix, limit)).await?))
}

/// One user group (`user_groups`) with the number of books in it.
#[derive(Debug, Clone, Serialize)]
pub struct GroupItem {
    pub id: i64,
    pub name: String,
    pub builtin: bool,
    /// Books of the library in the group (orphaned keys are not counted).
    pub books: i64,
}

pub fn group_list(conn: &Connection) -> anyhow::Result<Vec<GroupItem>> {
    let mut stmt = conn.prepare_cached(
        "SELECT g.id, g.name, g.builtin, \
         (SELECT count(*) FROM books b WHERE b.book_key IN \
            (SELECT book_key FROM user_group_books gb WHERE gb.group_id = g.id)) \
         FROM user_groups g ORDER BY g.builtin DESC, g.name, g.id",
    )?;
    let rows = stmt.query_map([], |r| {
        Ok(GroupItem { id: r.get(0)?, name: r.get(1)?, builtin: r.get::<_, Option<i64>>(2)?.unwrap_or(0) != 0, books: r.get(3)? })
    })?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

/// Display name of a group: the builtin "Favorites" (id 1) is translated.
pub fn group_display_name(id: i64, name: &str, lang: Lang) -> String {
    if id == 1 && name == "Favorites" {
        lang.t("web.favorites").to_owned()
    } else {
        name.to_owned()
    }
}

pub async fn groups(State(state): State<AppState>) -> AppResult<Json<Vec<GroupItem>>> {
    Ok(Json(state.pool.run(group_list).await?))
}

pub async fn update_status(State(state): State<AppState>) -> Json<UpdateStatus> {
    Json(state.update.status())
}

pub fn update_options(body: &[u8]) -> UpdateOptions {
    let mut o = UpdateOptions::default();
    for (k, v) in form_urlencoded::parse(body) {
        let on = matches!(v.as_ref(), "1" | "on" | "true" | "yes");
        match k.as_ref() {
            "retry_failed" => o.retry_failed = on,
            "remove_missing" => o.remove_missing = on,
            _ => {}
        }
    }
    o
}

/// Start an update. Requires a configured password (the auth middleware already checked the
/// credentials) and the desktop binary.
pub fn start_update(state: &AppState, opts: UpdateOptions) -> Result<(), AppError> {
    if !state.update_enabled() {
        return Err(AppError::new(
            StatusCode::FORBIDDEN,
            "updating is disabled: configure fb2lib_bin and a password",
        ));
    }
    match state.update.start(opts) {
        Ok(()) => Ok(()),
        Err(StartError::AlreadyRunning) => Err(AppError::new(StatusCode::CONFLICT, "an update is already running")),
        Err(StartError::Disabled) => Err(AppError::new(StatusCode::FORBIDDEN, "updating is disabled")),
    }
}

pub async fn update_start(State(state): State<AppState>, body: Bytes) -> AppResult<impl IntoResponse> {
    start_update(&state, update_options(&body))?;
    Ok((StatusCode::ACCEPTED, Json(state.update.status())))
}
