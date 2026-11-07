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

#[derive(Debug, Clone, Serialize)]
pub struct BookDetail {
    #[serde(flatten)]
    pub row: BookRow,
    pub annotation: Option<String>,
    pub keywords: Option<String>,
    pub doc_id: Option<String>,
    pub lib_id: Option<String>,
    /// Location relative to the library root, nested members joined with " / ".
    pub location: String,
    pub authors: Vec<AuthorRef>,
    pub genres: Vec<String>,
}

pub struct BookFile {
    pub archive_path: String,
    pub entry_path: String,
}

pub fn load_detail(conn: &Connection, id: i64) -> anyhow::Result<Option<(BookDetail, BookFile)>> {
    let sql = format!(
        "SELECT {}, b.annotation, b.keywords, b.doc_id, b.lib_id, b.archive_path, b.entry_path \
         FROM books b WHERE b.id = ?1",
        query::BOOK_COLUMNS
    );
    let found = conn
        .query_row(&sql, [id], |r| {
            let row = query::book_row(r)?;
            Ok((
                row,
                r.get::<_, Option<String>>(12)?,
                r.get::<_, Option<String>>(13)?,
                r.get::<_, Option<String>>(14)?,
                r.get::<_, Option<String>>(15)?,
                r.get::<_, String>(16)?,
                r.get::<_, Option<String>>(17)?.unwrap_or_default(),
            ))
        })
        .optional()?;
    let Some((row, annotation, keywords, doc_id, lib_id, archive_path, entry_path)) = found else {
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
    let rel = archive_path
        .strip_prefix(lib.as_str())
        .map(|s| s.trim_start_matches('/'))
        .unwrap_or_else(|| archive_path.rsplit('/').next().unwrap_or(&archive_path));
    let mut location = rel.to_owned();
    for seg in entry_path.split(ENTRY_SEPARATOR).filter(|s| !s.is_empty()) {
        location.push_str(" / ");
        location.push_str(seg);
    }
    Ok(Some((
        BookDetail { row, annotation, keywords, doc_id, lib_id, location, authors, genres },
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

struct Loaded {
    name: String,
    data: Vec<u8>,
}

/// Load the .fb2 bytes of one book (path safety enforced).
async fn load_book(state: &AppState, id: i64) -> AppResult<Loaded> {
    let (row, file, lib) = state
        .pool
        .run(move |c| {
            let lib = crate::db::setting(c, "absoluteLibraryPath")?;
            let sql = "SELECT b.author, b.title, b.archive_path, b.entry_path FROM books b WHERE b.id = ?1";
            let r = c
                .query_row(sql, [id], |r| {
                    Ok((
                        (r.get::<_, Option<String>>(0)?, r.get::<_, String>(1)?),
                        BookFile { archive_path: r.get(2)?, entry_path: r.get::<_, Option<String>>(3)?.unwrap_or_default() },
                    ))
                })
                .optional()?;
            Ok(r.map(|(row, file)| (row, file, lib)))
        })
        .await?
        .ok_or_else(AppError::not_found)?;
    let mount = state.config.library_root.clone();
    let data = tokio::task::spawn_blocking(move || {
        let lib = lib.map(PathBuf::from);
        let path = library::resolve_archive(&file.archive_path, lib.as_deref(), mount.as_deref())?;
        library::read_book(&path, &file.entry_path)
    })
    .await
    .map_err(|e| anyhow::anyhow!("read task failed: {e}"))??;
    let name = library::download_basename(row.0.as_deref(), &row.1, id);
    Ok(Loaded { name, data })
}

fn content_disposition(filename: &str, fallback: &str) -> HeaderValue {
    let encoded = percent_encoding::utf8_percent_encode(filename, percent_encoding::NON_ALPHANUMERIC);
    let v = format!("attachment; filename=\"{fallback}\"; filename*=UTF-8''{encoded}");
    HeaderValue::from_str(&v).unwrap_or_else(|_| HeaderValue::from_static("attachment"))
}

pub const FB2_MIME: &str = "application/x-fictionbook+xml";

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

pub async fn download(
    State(state): State<AppState>,
    Path(id): Path<i64>,
    Query(p): Query<DownloadParams>,
) -> AppResult<Response> {
    let book = load_book(&state, id).await?;
    match p.format.as_deref() {
        None | Some("") | Some("fb2") => {
            Ok(file_response(book.data, FB2_MIME, &format!("{}.fb2", book.name), &format!("{id}.fb2")))
        }
        Some("zip" | "fb2.zip") => {
            let inner = format!("{}.fb2", book.name);
            let zip = tokio::task::spawn_blocking(move || library::build_zip(&[ZipItem { name: inner, data: book.data }]))
                .await
                .map_err(|e| anyhow::anyhow!("zip task failed: {e}"))??;
            Ok(file_response(zip, "application/zip", &format!("{}.fb2.zip", book.name), &format!("{id}.fb2.zip")))
        }
        Some(other) => Err(AppError::bad_request(format!("unknown format {other:?} (fb2|zip)"))),
    }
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
            Ok(b) => items.push(ZipItem { name: format!("{}.fb2", b.name), data: b.data }),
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
