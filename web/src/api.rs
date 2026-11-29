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
use crate::{convert, kindle, AppState};

/// Maximum number of books in one "download selected" zip.
pub const MAX_SELECTED: usize = 100;
/// Maximum total size (by `book_size`) of the files in one "download selected" zip.
pub const MAX_SELECTED_BYTES: u64 = 256 * 1024 * 1024;

pub async fn health(State(state): State<AppState>) -> AppResult<Json<serde_json::Value>> {
    let books: i64 = state
        .pool
        .run(|c| Ok(query::count_books(c, &query::Filter::default(), false)?))
        .await?;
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

/// Parse the parameters and resolve the filters that need more than one SQL condition:
/// full-text words (the collection's full-text index), "also in another collection" (all
/// collections) and "opened in the app" (a column newer desktop versions add).
pub async fn prepare_page(state: &AppState, params: &BookParams) -> AppResult<query::Page> {
    let mut page = params.to_page().map_err(AppError::bad_request)?;
    let f = &mut page.filter;
    if let Some(text) = f.fulltext.clone() {
        match &state.fulltext {
            Some(ft) => f.only_keys = Some(std::sync::Arc::new(ft.matching_keys(&text).await?)),
            None => f.impossible = true, // no index for this collection: nothing matches
        }
    }
    if let Some(mode) = f.also_in {
        if state.insights.available() {
            let ids: Vec<i64> = state.insights.also_elsewhere(state.current).await?.iter().copied().collect();
            if mode == 1 {
                f.only_ids = Some(std::sync::Arc::new(ids));
            } else {
                f.exclude_ids = Some(std::sync::Arc::new(ids));
            }
        }
    }
    if f.opened && !state.pool.run(|c| crate::db::has_column(c, "user_books", "opened_at")).await? {
        f.impossible = true;
    }
    Ok(page)
}

pub async fn fetch_page(state: &AppState, params: &BookParams, with_total: bool) -> AppResult<BookPage> {
    let page = prepare_page(state, params).await?;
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

/// One file of a book (multi-format books have several, docs/schema.md "Multi-format books").
#[derive(Debug, Clone, Serialize)]
pub struct FileInfo {
    /// Row id of this file (the book's own id for its main file).
    pub id: i64,
    pub format: String,
    pub size: Option<i64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub page_count: Option<i64>,
    pub download_url: String,
}

#[derive(Debug, Clone, Serialize)]
pub struct BookDetail {
    #[serde(flatten)]
    pub row: BookRow,
    /// Set when this row is another format of book `format_of` (such rows are hidden in lists).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub format_of: Option<i64>,
    /// Every file of the book, the main one first.
    pub files: Vec<FileInfo>,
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

fn row_format(v: Option<String>) -> String {
    v.filter(|f| !f.is_empty()).unwrap_or_else(|| "fb2".into())
}

/// Put the collection prefix (`/c/<id>`, "" with one collection) in front of a detail's URLs.
pub fn prefix_detail(d: &mut BookDetail, base: &str) {
    if base.is_empty() {
        return;
    }
    d.cover_url = format!("{base}{}", d.cover_url);
    for f in &mut d.files {
        f.download_url = format!("{base}{}", f.download_url);
    }
}

/// Download URL of one format of book `primary` (`own` = the book's main format).
pub fn download_url(primary: i64, format: &str, own: &str) -> String {
    if format == own {
        format!("/api/books/{primary}/download")
    } else {
        format!("/api/books/{primary}/download?format={}", crate::formats::extension(format))
    }
}

/// All files of the book `primary` (its own row and its `format_of` rows): the main file
/// first, then in `formats` order (`order`), then by id.
fn book_files(conn: &Connection, primary: i64, own: &str, order: &[String]) -> anyhow::Result<Vec<FileInfo>> {
    let mut stmt = conn.prepare_cached(
        "SELECT id, format, book_size, page_count FROM books WHERE id = ?1 OR format_of = ?1 ORDER BY id",
    )?;
    let mut files = stmt
        .query_map([primary], |r| {
            Ok(FileInfo {
                id: r.get(0)?,
                format: row_format(r.get(1)?),
                size: r.get(2)?,
                page_count: r.get::<_, Option<i64>>(3)?.filter(|n| *n > 0),
                download_url: String::new(),
            })
        })?
        .collect::<rusqlite::Result<Vec<_>>>()?;
    files.sort_by_key(|f| (f.id != primary, order.iter().position(|o| *o == f.format).unwrap_or(usize::MAX), f.id));
    let mut seen = std::collections::HashSet::new();
    for f in &mut files {
        // `?format=` reaches the first file of a format; a second one only by its own id.
        f.download_url = if seen.insert(f.format.clone()) {
            download_url(primary, &f.format, own)
        } else {
            format!("/api/books/{}/download", f.id)
        };
    }
    Ok(files)
}

pub fn load_detail(conn: &Connection, id: i64) -> anyhow::Result<Option<(BookDetail, BookFile)>> {
    let sql = format!(
        "SELECT {}, b.annotation, b.keywords, b.doc_id, b.lib_id, b.archive_path, b.entry_path, b.book_key, \
         b.format_of FROM books b WHERE b.id = ?1",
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
                r.get::<_, Option<i64>>(N + 7)?,
            ))
        })
        .optional()?;
    let Some((row, annotation, keywords, doc_id, lib_id, archive_path, entry_path, book_key, format_of)) = found else {
        return Ok(None);
    };
    let files = match format_of {
        None => book_files(conn, id, &row.format, &row.formats)?,
        Some(p) => {
            let primary: Option<(Option<String>, Option<String>)> = conn
                .query_row("SELECT format, formats FROM books WHERE id = ?1", [p], |r| Ok((r.get(0)?, r.get(1)?)))
                .optional()?;
            match primary {
                Some((f, fs)) => {
                    let f = row_format(f);
                    let order = crate::formats::list(&f, fs.as_deref());
                    book_files(conn, p, &f, &order)?
                }
                // Dangling format_of (primary gone): the row is its own book.
                None => book_files(conn, id, &row.format, &row.formats)?,
            }
        }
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
            format_of,
            files,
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
    let base = state.base.clone();
    d.map(|(mut d, _)| {
        prefix_detail(&mut d, &base);
        Json(d)
    })
    .ok_or_else(AppError::not_found)
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct DownloadParams {
    pub format: Option<String>,
}

/// What is needed to read one book file.
struct BookMeta {
    id: i64,
    author: Option<String>,
    title: String,
    file: BookFile,
    format: String,
    size: Option<i64>,
    lib: Option<String>,
}

const META_COLUMNS: &str = "b.id, b.author, b.title, b.archive_path, b.entry_path, b.format, b.book_size";

fn meta_row(r: &rusqlite::Row<'_>, lib: &Option<String>) -> rusqlite::Result<BookMeta> {
    Ok(BookMeta {
        id: r.get(0)?,
        author: r.get(1)?,
        title: r.get(2)?,
        file: BookFile { archive_path: r.get(3)?, entry_path: r.get::<_, Option<String>>(4)?.unwrap_or_default() },
        format: row_format(r.get(5)?),
        size: r.get(6)?,
        lib: lib.clone(),
    })
}

/// Which file of a book to read.
#[derive(Clone)]
enum Want {
    /// The row's own file.
    Own,
    /// The file in this format among the book's files (the requested row first).
    Format(String),
    /// The own file if it can have a cover, else the first fb2/epub file of the book.
    Cover,
}

/// Find the file of book `id`: `None` = no such book, `Some(None)` = the book has no such file.
fn find_meta(c: &Connection, id: i64, want: &Want) -> anyhow::Result<Option<Option<BookMeta>>> {
    let lib = crate::db::setting(c, "absoluteLibraryPath")?;
    let sql = format!("SELECT {META_COLUMNS}, b.format_of FROM books b WHERE b.id = ?1");
    let Some((own, format_of)) =
        c.query_row(&sql, [id], |r| Ok((meta_row(r, &lib)?, r.get::<_, Option<i64>>(7)?))).optional()?
    else {
        return Ok(None);
    };
    let (cond, fmt) = match want {
        Want::Own => return Ok(Some(Some(own))),
        Want::Format(f) if *f == own.format => return Ok(Some(Some(own))),
        Want::Cover if crate::formats::has_cover(&own.format) => return Ok(Some(Some(own))),
        Want::Format(f) => ("b.format = ?3", Some(f.clone())),
        Want::Cover => ("b.format IN ('fb2', 'epub') AND ?3 IS NULL", None),
    };
    let sql = format!(
        "SELECT {META_COLUMNS} FROM books b WHERE (b.id = ?1 OR b.format_of = ?1) AND {cond} \
         ORDER BY b.id = ?2 DESC, b.id = ?1 DESC, b.id LIMIT 1"
    );
    let primary = format_of.unwrap_or(id);
    Ok(Some(c.query_row(&sql, rusqlite::params![primary, id, fmt], |r| meta_row(r, &lib)).optional()?))
}

async fn book_meta(state: &AppState, id: i64, want: Want) -> AppResult<Option<BookMeta>> {
    state.pool.run(move |c| find_meta(c, id, &want)).await?.ok_or_else(AppError::not_found)
}

fn resolve_path(state: &AppState, meta: &BookMeta) -> AppResult<PathBuf> {
    let mount = state.config.library_root.as_deref();
    let lib = meta.lib.as_deref().map(std::path::Path::new);
    Ok(library::resolve_archive(&meta.file.archive_path, lib, mount)?)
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
    format: String,
}

impl Loaded {
    fn file_name(&self) -> String {
        format!("{}.{}", self.name, crate::formats::extension(&self.format))
    }
}

/// Load the bytes of one book file (path safety enforced).
async fn load_book(state: &AppState, meta: BookMeta) -> AppResult<Loaded> {
    let data = read_file(state, &meta).await?;
    let name = library::download_basename(meta.author.as_deref(), &meta.title, meta.id);
    Ok(Loaded { name, data, format: meta.format })
}

fn content_disposition(filename: &str, fallback: &str) -> HeaderValue {
    let encoded = percent_encoding::utf8_percent_encode(filename, percent_encoding::NON_ALPHANUMERIC);
    let v = format!("attachment; filename=\"{fallback}\"; filename*=UTF-8''{encoded}");
    HeaderValue::from_str(&v).unwrap_or_else(|_| HeaderValue::from_static("attachment"))
}

pub const FB2_MIME: &str = "application/x-fictionbook+xml";
pub const EPUB_MIME: &str = "application/epub+zip";

fn file_headers(resp: &mut Response, mime: &'static str, len: u64, filename: &str, fallback: &str) {
    let h = resp.headers_mut();
    h.insert(header::CONTENT_TYPE, HeaderValue::from_static(mime));
    h.insert(header::CONTENT_LENGTH, HeaderValue::from(len));
    h.insert(header::CONTENT_DISPOSITION, content_disposition(filename, fallback));
    h.insert(header::CACHE_CONTROL, HeaderValue::from_static("private, max-age=3600"));
}

fn file_response(data: Vec<u8>, mime: &'static str, filename: &str, fallback: &str) -> Response {
    let len = data.len() as u64;
    let mut resp = Response::new(Body::from(Bytes::from(data)));
    file_headers(&mut resp, mime, len, filename, fallback);
    resp
}

const STREAM_CHUNK: usize = 256 * 1024;

/// Stream a plain file (PDFs/DjVu can be hundreds of MB: never read them into memory).
async fn stream_response(path: PathBuf, mime: &'static str, filename: &str, fallback: &str) -> AppResult<Response> {
    use tokio::io::AsyncReadExt;
    let what = path.display().to_string();
    let file = tokio::fs::File::open(&path).await.map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => library::BookError::NotFound(what.clone()),
        _ => library::BookError::Io(format!("{what}: {e}")),
    })?;
    let len = file.metadata().await.map_err(|e| library::BookError::Io(format!("{what}: {e}")))?.len();
    let stream = futures_util::stream::unfold((Some(file), len), |(file, left)| async move {
        let mut f = file?;
        if left == 0 {
            return None;
        }
        // Never send more than Content-Length, even if the file grows meanwhile.
        let mut buf = vec![0u8; STREAM_CHUNK.min(left as usize)];
        match f.read(&mut buf).await {
            Ok(0) => Some((Err(std::io::Error::new(std::io::ErrorKind::UnexpectedEof, "file shrank")), (None, 0))),
            Ok(n) => {
                buf.truncate(n);
                Some((Ok(Bytes::from(buf)), (Some(f), left - n as u64)))
            }
            Err(e) => Some((Err(e), (None, 0))),
        }
    });
    let mut resp = Response::new(Body::from_stream(stream));
    file_headers(&mut resp, mime, len, filename, fallback);
    Ok(resp)
}

/// `GET /api/books/{id}/download[?format=...]`. Without `format` the book's own file is sent
/// with its MIME type (docs/schema.md "Formats"). `format=<fmt>` sends the book's file in that
/// format (another file of a multi-format book; 400 if it has none); `zip` (`.fb2.zip`)
/// exists only for FB2 files. Plain files are streamed.
pub async fn download(
    State(state): State<AppState>,
    Path(id): Path<i64>,
    Query(p): Query<DownloadParams>,
) -> AppResult<Response> {
    let requested = p.format.as_deref().map(str::trim).unwrap_or("").to_ascii_lowercase();
    let (want, zip) = match requested.as_str() {
        "" => (Want::Own, false),
        "zip" | "fb2.zip" => (Want::Format("fb2".into()), true),
        f if crate::formats::is_valid(f) => (Want::Format(f.to_owned()), false),
        other => return Err(AppError::bad_request(format!("unknown format {other:?}"))),
    };
    let Some(meta) = book_meta(&state, id, want).await? else {
        return Err(AppError::bad_request(format!("unknown format {requested:?}: the book has no such file")));
    };
    let name = library::download_basename(meta.author.as_deref(), &meta.title, id);
    if zip {
        let book = load_book(&state, meta).await?;
        let inner = format!("{name}.fb2");
        let zip = tokio::task::spawn_blocking(move || library::build_zip(&[ZipItem { name: inner, data: book.data }]))
            .await
            .map_err(|e| anyhow::anyhow!("zip task failed: {e}"))??;
        return Ok(file_response(zip, "application/zip", &format!("{name}.fb2.zip"), &format!("{id}.fb2.zip")));
    }
    let mime = crate::formats::mime(&meta.format);
    let ext = crate::formats::extension(&meta.format);
    let (filename, fallback) = (format!("{name}.{ext}"), format!("{id}.{ext}"));
    if meta.file.entry_path.is_empty() {
        let path = resolve_path(&state, &meta)?;
        return stream_response(path, mime, &filename, &fallback).await;
    }
    let data = read_file(&state, &meta).await?;
    Ok(file_response(data, mime, &filename, &fallback))
}

/// `GET /books/{id}/cover` (also `/api/books/{id}/cover`): the cover image from the FB2
/// `<coverpage>` or the EPUB cover item (of a multi-format book: from its fb2/epub file);
/// 404 when there is none. Other formats (PDF, DjVu, ...) are never opened for a cover.
pub async fn cover(
    State(state): State<AppState>,
    Path(id): Path<i64>,
    headers: axum::http::HeaderMap,
) -> AppResult<Response> {
    let Some(meta) = book_meta(&state, id, Want::Cover).await? else {
        return Err(AppError::new(StatusCode::NOT_FOUND, "no cover"));
    };
    let etag = format!("\"cover-{id}-{}-{}-{}\"", meta.id, meta.size.unwrap_or(0), meta.format);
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
    let mut total: u64 = 0;
    for id in ids {
        let meta = match book_meta(&state, id, Want::Own).await {
            Ok(Some(m)) => m,
            Ok(None) => continue,
            Err(e) => {
                errors.push(format!("book {id}: {}", e.message));
                continue;
            }
        };
        // Big files (PDF, DjVu, ...) would make the in-memory zip huge: download them separately.
        let size = meta.size.unwrap_or(0).max(0) as u64;
        if total + size > MAX_SELECTED_BYTES {
            errors.push(format!("book {id}: too large for a combined download, download it separately"));
            continue;
        }
        total += size;
        match load_book(&state, meta).await {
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
            (SELECT book_key FROM user_group_books gb WHERE gb.group_id = g.id) \
            AND b.id NOT IN (SELECT id FROM books WHERE format_of IS NOT NULL)) \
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
            "updating is disabled: configure libkeeper_bin and a password",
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

/// What a converted download or a Kindle mail is made from: one file of the book and the
/// library metadata to write into it.
struct ConvertSource {
    file: BookMeta,
    meta: convert::Meta,
}

/// The book's metadata and the file in the first available format of `prefer` (None = the book
/// has none of them). 404 when there is no such book.
async fn convert_source(state: &AppState, id: i64, prefer: &'static [&'static str]) -> AppResult<Option<ConvertSource>> {
    let found = state
        .pool
        .run(move |c| {
            let Some((d, _)) = load_detail(c, id)? else { return Ok(None) };
            let formats: Vec<String> = d.files.iter().map(|f| f.format.clone()).collect();
            let b = &d.row;
            let authors = if d.authors.is_empty() {
                b.author.as_deref().unwrap_or("").split(", ").filter(|a| !a.trim().is_empty()).map(str::to_owned).collect()
            } else {
                d.authors.iter().map(|a| a.name.clone()).collect()
            };
            let meta = convert::Meta {
                title: b.title.clone(),
                authors,
                series: b.series.clone(),
                series_number: b.series_number,
                language: b.language.clone(),
                year: b.year,
                genres: d.genres.clone(),
                annotation: d.annotation.clone(),
            };
            let Some(format) = prefer.iter().find(|p| formats.iter().any(|f| f == *p)) else {
                return Ok(Some((meta, None)));
            };
            let file = find_meta(c, id, &Want::Format((*format).to_owned()))?.flatten();
            Ok(Some((meta, file)))
        })
        .await?;
    let Some((meta, file)) = found else { return Err(AppError::not_found()) };
    Ok(file.map(|file| ConvertSource { file, meta }))
}

fn convert_error(e: convert::ConvertError) -> AppError {
    match e {
        convert::ConvertError::Failed(m) => AppError::new(StatusCode::UNPROCESSABLE_ENTITY, format!("cannot convert: {m}")),
        convert::ConvertError::Unavailable(m) => {
            tracing::error!("converter: {m}");
            AppError::new(StatusCode::SERVICE_UNAVAILABLE, "the converter is not available")
        }
    }
}

/// `GET /api/books/{id}/convert/{target}`: the book converted to `epub`, `kepub`, `azw3` or
/// `mobi` from its EPUB or FB2 file (desktop converter; needs `converter`). `kindle` is the EPUB
/// Send to Kindle gets, for Amazon's upload page.
pub async fn convert(State(state): State<AppState>, Path((id, target)): Path<(i64, String)>) -> AppResult<Response> {
    if state.converter.is_none() {
        return Err(AppError::new(StatusCode::NOT_FOUND, "converting is not configured"));
    }
    let t = convert::target(if target == "kindle" { "epub" } else { &target })
        .ok_or_else(|| AppError::bad_request(format!("unknown format {target:?}")))?;
    let file = export_converted(&state, id, &target).await?;
    Ok(file_response(file.data, t.mime, &file.name, &format!("{id}.{}", t.ext)))
}

/// The files Send to Kindle can use, best first (FB2 is converted to EPUB).
pub const KINDLE_SOURCES: &[&str] = &["epub", "fb2", "pdf", "docx", "doc", "rtf"];

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct KindleParams {
    /// Index of the configured Kindle address.
    pub to: usize,
}

/// Send book `id` to configured Kindle address number `to`: its EPUB, else its FB2 converted to
/// EPUB, else a PDF/DOC/DOCX/RTF file. Returns the address.
pub async fn kindle_send(state: &AppState, id: i64, to: usize) -> AppResult<String> {
    const PREFER: &[&str] = KINDLE_SOURCES;
    let kindle = state.kindle.clone().ok_or_else(|| AppError::new(StatusCode::NOT_FOUND, "Send to Kindle is not configured"))?;
    if to >= kindle.addresses().len() {
        return Err(AppError::bad_request("unknown Kindle address"));
    }
    let Some(src) = convert_source(state, id, PREFER).await? else {
        return Err(AppError::new(StatusCode::UNPROCESSABLE_ENTITY, "Amazon does not accept this book's formats"));
    };
    if src.file.size.is_some_and(|s| s as usize > kindle::MAX_BYTES) {
        return Err(AppError::new(StatusCode::UNPROCESSABLE_ENTITY, "the book is larger than Amazon's 50 MB limit"));
    }
    let name = library::download_basename(src.file.author.as_deref(), &src.file.title, id);
    let from = src.file.format.clone();
    let book = load_book(state, src.file).await?;
    let (data, ext) = if from == "fb2" {
        let converter = state.converter.clone().ok_or_else(|| AppError::new(StatusCode::NOT_FOUND, "converting is not configured"))?;
        (converter.convert_for_kindle(book.data, "fb2", &src.meta).await.map_err(convert_error)?, "epub".to_owned())
    } else if from == "epub" && state.converter.is_some() {
        // Written again by the converter (plain fonts, library metadata, typography; a fixed-layout
        // EPUB comes back unchanged). Sent as it is when the converter cannot read it.
        let converter = state.converter.clone().expect("checked");
        match converter.convert_for_kindle(book.data.clone(), "epub", &src.meta).await {
            Ok(cleaned) => (cleaned, from),
            Err(e) => {
                tracing::warn!("sending book {id} as it is: {e}");
                (book.data, from)
            }
        }
    } else {
        (book.data, from)
    };
    if data.len() > kindle::MAX_BYTES {
        return Err(AppError::new(StatusCode::UNPROCESSABLE_ENTITY, "the book is larger than Amazon's 50 MB limit"));
    }
    let file_name = format!("{name}.{ext}");
    let temp = tokio::task::spawn_blocking(move || kindle::TempFile::write(&file_name, &data))
        .await
        .map_err(|e| anyhow::anyhow!("temp file task failed: {e}"))?
        .map_err(|e| anyhow::anyhow!("writing a temporary file: {e}"))?;
    kindle.send(&temp.path, to).await.map_err(|m| AppError::new(StatusCode::BAD_GATEWAY, m))
}

/// `POST /api/books/{id}/kindle` with `to=<n>` (default 0) → `{"sent_to": "..."}`.
pub async fn send_to_kindle(State(state): State<AppState>, Path(id): Path<i64>, body: Bytes) -> AppResult<Json<serde_json::Value>> {
    let p: KindleParams = serde_urlencoded::from_bytes(&body).map_err(AppError::bad_request)?;
    let address = kindle_send(&state, id, p.to).await?;
    Ok(Json(serde_json::json!({ "sent_to": address })))
}

/// One book of the export list.
#[derive(Debug, Clone)]
pub struct ExportBook {
    pub id: i64,
    pub title: String,
    pub author: Option<String>,
    /// The row's own format, then the formats of its other files.
    pub format: String,
    pub formats: Vec<String>,
    pub size: Option<i64>,
}

/// The books of the export list (ids no longer in the library are left out).
pub async fn export_books(state: &AppState, ids: Vec<i64>) -> AppResult<Vec<ExportBook>> {
    Ok(state
        .pool
        .run(move |c| {
            let mut own = c.prepare_cached("SELECT id, title, author, format, book_size FROM books WHERE id = ?1")?;
            let mut others = c.prepare_cached("SELECT format FROM books WHERE format_of = ?1 ORDER BY id")?;
            let mut out = Vec::new();
            for id in ids {
                let found = own
                    .query_row([id], |r| {
                        let format: String = r.get(3)?;
                        Ok(ExportBook {
                            id: r.get(0)?,
                            title: r.get(1)?,
                            author: r.get(2)?,
                            formats: vec![format.clone()],
                            format,
                            size: r.get(4)?,
                        })
                    })
                    .optional()?;
                let Some(mut b) = found else { continue };
                for f in others.query_map([id], |r| r.get::<_, String>(0))? {
                    let f = f?;
                    if !b.formats.contains(&f) {
                        b.formats.push(f);
                    }
                }
                out.push(b);
            }
            Ok(out)
        })
        .await?)
}

/// What exporting a book in `target` ("" = its own file; a converter target; "kindle") takes.
enum ExportWay {
    /// This file of the book as it is (`Format(own)` = its own file).
    File(Want),
    /// Converted from its EPUB / FB2 file.
    Convert,
}

fn export_way(b: &ExportBook, target: &str) -> (ExportWay, bool) {
    if target.is_empty() {
        return (ExportWay::File(Want::Own), true);
    }
    // A format the book already has is taken as it is (like the book page's buttons).
    if target != "kindle" && b.formats.iter().any(|f| f == target) {
        return (ExportWay::File(Want::Format(target.to_owned())), true);
    }
    if convert::source_format(&b.formats).is_some() {
        return (ExportWay::Convert, true);
    }
    (ExportWay::File(Want::Own), false)
}

/// Link (without the collection prefix) that downloads book `b` in `target`, for separate files.
pub fn export_url(b: &ExportBook, target: &str) -> String {
    match export_way(b, target) {
        (ExportWay::Convert, _) => format!("/api/books/{}/convert/{target}", b.id),
        (ExportWay::File(Want::Format(f)), _) => download_url(b.id, &f, &b.format),
        _ => download_url(b.id, &b.format, &b.format),
    }
}

/// Is `target` something the export can make ("" = the files as they are)?
pub fn export_target_ok(state: &AppState, target: &str) -> bool {
    target.is_empty() || (state.converter.is_some() && (target == "kindle" || convert::target(target).is_some()))
}

/// The books in one zip, as they are (`target` "") or converted. A book that cannot be converted
/// (no EPUB / FB2 file) goes in as it is; problems are listed in `errors.txt`.
pub async fn export_zip(state: &AppState, books: Vec<ExportBook>, target: &str) -> AppResult<Response> {
    if !export_target_ok(state, target) {
        return Err(AppError::bad_request(format!("unknown format {target:?}")));
    }
    if books.is_empty() {
        return Err(AppError::bad_request("the export list is empty"));
    }
    let mut items = Vec::new();
    let mut errors = Vec::new();
    let mut total: u64 = 0;
    for b in books {
        let label = format!("{} (#{})", b.title, b.id);
        let (way, convertible) = export_way(&b, target);
        if !convertible {
            errors.push(format!("{label}: no EPUB or FB2 file to convert, added as {}", b.format));
        }
        let item = match way {
            ExportWay::File(want) => match book_meta(state, b.id, want).await {
                Ok(Some(meta)) => {
                    let size = meta.size.unwrap_or(0).max(0) as u64;
                    if total + size > MAX_SELECTED_BYTES {
                        errors.push(format!("{label}: too large for one zip, download it separately"));
                        continue;
                    }
                    load_book(state, meta).await.map(|l| ZipItem { name: l.file_name(), data: l.data })
                }
                Ok(None) => Err(AppError::not_found()),
                Err(e) => Err(e),
            },
            ExportWay::Convert => export_converted(state, b.id, target).await,
        };
        match item {
            Ok(item) => {
                total += item.data.len() as u64;
                if total > MAX_SELECTED_BYTES {
                    errors.push(format!("{label}: too large for one zip, download it separately"));
                    total -= item.data.len() as u64;
                    continue;
                }
                items.push(item);
            }
            Err(e) => errors.push(format!("{label}: {}", e.message)),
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

async fn export_converted(state: &AppState, id: i64, target: &str) -> AppResult<ZipItem> {
    let converter = state.converter.clone().ok_or_else(|| AppError::new(StatusCode::NOT_FOUND, "converting is not configured"))?;
    let for_kindle = target == "kindle";
    let t = convert::target(if for_kindle { "epub" } else { target })
        .ok_or_else(|| AppError::bad_request(format!("unknown format {target:?}")))?;
    let Some(src) = convert_source(state, id, &["epub", "fb2"]).await? else {
        return Err(AppError::bad_request("the book has no EPUB or FB2 file to convert"));
    };
    let name = library::download_basename(src.file.author.as_deref(), &src.file.title, id);
    let from = src.file.format.clone();
    let book = load_book(state, src.file).await?;
    let data = if for_kindle {
        converter.convert_for_kindle(book.data, &from, &src.meta).await
    } else {
        converter.convert(book.data, &from, t.name, &src.meta).await
    }
    .map_err(convert_error)?;
    Ok(ZipItem { name: format!("{name}.{}", t.ext), data })
}
