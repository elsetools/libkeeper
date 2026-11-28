//! OPDS 1.2 catalog (Atom). Links are root-relative; the OpenSearch description uses an
//! absolute URL built from the Host header.

use std::collections::HashMap;

use axum::extract::{Path, Query, State};
use axum::http::{header, HeaderMap, HeaderValue};
use axum::response::{IntoResponse, Response};
use percent_encoding::{utf8_percent_encode, NON_ALPHANUMERIC};
use quick_xml::events::{BytesDecl, BytesEnd, BytesStart, BytesText, Event};
use quick_xml::Writer;
use rusqlite::Connection;
use serde::Deserialize;

use crate::error::{AppError, AppResult};
use crate::facets::{self, Drill};
use crate::genres;
use crate::i18n::Lang;
use crate::query::{self, BookPage, BookParams, BookRow};
use crate::AppState;

pub const NAV_TYPE: &str = "application/atom+xml;profile=opds-catalog;kind=navigation";
pub const ACQ_TYPE: &str = "application/atom+xml;profile=opds-catalog;kind=acquisition";
const PAGE_SIZE: &str = "50";

fn enc(s: &str) -> String {
    utf8_percent_encode(s, NON_ALPHANUMERIC).to_string()
}

/// Atom timestamp from settings.lastScan (ISO-8601, maybe without zone).
fn atom_time(s: Option<&str>) -> String {
    match s.map(str::trim).filter(|s| s.len() >= 10) {
        None => "1970-01-01T00:00:00Z".into(),
        Some(s) if s.len() == 10 => format!("{s}T00:00:00Z"),
        Some(s) => {
            let s = s.replacen(' ', "T", 1);
            let tail = s.get(11..).unwrap_or("");
            let has_zone = s.ends_with('Z') || tail.contains('+') || tail.contains('-');
            if has_zone {
                s
            } else {
                format!("{s}Z")
            }
        }
    }
}

struct Xml {
    w: Writer<Vec<u8>>,
    /// Collection link prefix ("" or `/c/<id>`), put in front of every root-relative href/uri.
    base: String,
    /// `urn:libkeeper:<collection id>:` with several collections (book ids repeat across them).
    urn: String,
}

type XmlResult = Result<(), std::io::Error>;

impl Xml {
    fn new(state: &AppState) -> Xml {
        let mut w = Writer::new_with_indent(Vec::new(), b' ', 1);
        w.write_event(Event::Decl(BytesDecl::new("1.0", Some("UTF-8"), None))).expect("write to Vec");
        let several = state.collections.len() > 1;
        let urn = if several { format!("urn:libkeeper:{}:", state.collection().id) } else { "urn:libkeeper:".into() };
        Xml { w, base: state.base.to_string(), urn }
    }
    /// A writer without collection prefix (the list of collections).
    fn plain() -> Xml {
        let mut w = Writer::new_with_indent(Vec::new(), b' ', 1);
        w.write_event(Event::Decl(BytesDecl::new("1.0", Some("UTF-8"), None))).expect("write to Vec");
        Xml { w, base: String::new(), urn: "urn:libkeeper:".into() }
    }
    fn href(&self, v: &str) -> String {
        if !self.base.is_empty() && v.starts_with('/') && !v.starts_with("//") {
            format!("{}{v}", self.base)
        } else {
            v.to_owned()
        }
    }
    fn element(&self, name: &str, attrs: &[(&str, &str)]) -> BytesStart<'static> {
        let mut el = BytesStart::new(name.to_owned());
        for (k, v) in attrs {
            if *k == "href" {
                el.push_attribute((*k, self.href(v).as_str()));
            } else {
                el.push_attribute((*k, *v));
            }
        }
        el
    }
    fn start(&mut self, name: &str, attrs: &[(&str, &str)]) -> XmlResult {
        let el = self.element(name, attrs);
        self.w.write_event(Event::Start(el))
    }
    fn end(&mut self, name: &str) -> XmlResult {
        self.w.write_event(Event::End(BytesEnd::new(name)))
    }
    fn empty(&mut self, name: &str, attrs: &[(&str, &str)]) -> XmlResult {
        let el = self.element(name, attrs);
        self.w.write_event(Event::Empty(el))
    }
    fn text(&mut self, name: &str, attrs: &[(&str, &str)], text: &str) -> XmlResult {
        self.start(name, attrs)?;
        let text = match name {
            "uri" => self.href(text),
            "id" => match text.strip_prefix("urn:libkeeper:") {
                Some(rest) => format!("{}{rest}", self.urn),
                None => text.to_owned(),
            },
            _ => text.to_owned(),
        };
        let clean: String = text.chars().filter(|c| !c.is_control() || matches!(c, '\n' | '\t')).collect();
        self.w.write_event(Event::Text(BytesText::new(&clean)))?;
        self.end(name)
    }
    fn link(&mut self, rel: &str, ty: &str, href: &str) -> XmlResult {
        self.empty("link", &[("rel", rel), ("type", ty), ("href", href)])
    }
    fn finish(self) -> Vec<u8> {
        self.w.into_inner()
    }
}

struct FeedHead<'a> {
    id: &'a str,
    title: &'a str,
    updated: &'a str,
    self_href: &'a str,
    kind: &'a str,
}

fn feed_start(x: &mut Xml, h: &FeedHead<'_>) -> XmlResult {
    x.start(
        "feed",
        &[
            ("xmlns", "http://www.w3.org/2005/Atom"),
            ("xmlns:dc", "http://purl.org/dc/terms/"),
            ("xmlns:opds", "http://opds-spec.org/2010/catalog"),
            ("xmlns:opensearch", "http://a9.com/-/spec/opensearch/1.1/"),
        ],
    )?;
    x.text("id", &[], h.id)?;
    x.text("title", &[], h.title)?;
    x.text("updated", &[], h.updated)?;
    x.start("author", &[])?;
    x.text("name", &[], "LibKeeper")?;
    x.end("author")?;
    x.link("self", h.kind, h.self_href)?;
    x.link("start", NAV_TYPE, "/opds")?;
    x.link("up", NAV_TYPE, "/opds")?;
    x.link("search", "application/opensearchdescription+xml", "/opds/opensearch.xml")?;
    x.link("search", ACQ_TYPE, "/opds/search?q={searchTerms}")
}

fn nav_entry(x: &mut Xml, id: &str, title: &str, href: &str, kind: &str, content: &str, updated: &str) -> XmlResult {
    x.start("entry", &[])?;
    x.text("title", &[], title)?;
    x.text("id", &[], id)?;
    x.text("updated", &[], updated)?;
    x.link("subsection", kind, href)?;
    x.text("content", &[("type", "text")], content)?;
    x.end("entry")
}

fn atom_response(body: Vec<u8>, kind: &'static str) -> Response {
    let mut r = body.into_response();
    let ct = format!("{kind};charset=utf-8");
    r.headers_mut().insert(header::CONTENT_TYPE, HeaderValue::from_str(&ct).expect("static mime"));
    r
}

fn io_err(e: std::io::Error) -> AppError {
    AppError::from(anyhow::Error::from(e))
}

struct Ctx {
    updated: String,
    title: String,
    lang: Lang,
}

async fn ctx(state: &AppState, headers: &HeaderMap) -> AppResult<Ctx> {
    let s = state.pool.run(crate::db::library_settings).await?;
    let title = if state.collections.len() > 1 {
        state.collection().name.clone()
    } else {
        state.config.collections.first().and_then(|c| c.name.clone()).or(s.collection_name).unwrap_or_else(|| "LibKeeper".into())
    };
    Ok(Ctx {
        updated: atom_time(s.last_scan.as_deref()),
        title,
        lang: Lang::from_headers(headers),
    })
}

pub async fn root(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    if state.root_alias {
        return collections_feed(&state, &headers).await;
    }
    let c = ctx(&state, &headers).await?;
    let l = c.lang;
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id: "urn:libkeeper:root", title: &c.title, updated: &c.updated, self_href: "/opds", kind: NAV_TYPE })?;
        nav_entry(&mut x, "urn:libkeeper:new", l.t("web.new_arrivals"), "/opds/new", ACQ_TYPE, l.t("web.new_arrivals"), &c.updated)?;
        nav_entry(&mut x, "urn:libkeeper:authors", l.t("web.by_author"), "/opds/authors", NAV_TYPE, l.t("web.by_author"), &c.updated)?;
        nav_entry(&mut x, "urn:libkeeper:genres", l.t("web.by_genre"), "/opds/genres", NAV_TYPE, l.t("web.by_genre"), &c.updated)?;
        nav_entry(&mut x, "urn:libkeeper:series", l.t("web.by_series"), "/opds/series", NAV_TYPE, l.t("web.by_series"), &c.updated)?;
        nav_entry(&mut x, "urn:libkeeper:groups", l.t("web.groups"), "/opds/groups", NAV_TYPE, l.t("web.groups"), &c.updated)?;
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), NAV_TYPE))
}

/// `/opds` with several collections: one navigation entry per collection.
async fn collections_feed(state: &AppState, headers: &HeaderMap) -> AppResult<Response> {
    let l = Lang::from_headers(headers);
    let mut updated = Vec::new();
    for c in state.collections.iter() {
        let s = c.pool.run(crate::db::library_settings).await?;
        updated.push(atom_time(s.last_scan.as_deref()));
    }
    let newest = updated.iter().max().cloned().unwrap_or_else(|| atom_time(None));
    let title = l.t("web.collections");
    let mut x = Xml::plain();
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id: "urn:libkeeper:collections", title, updated: &newest, self_href: "/opds", kind: NAV_TYPE })?;
        for (c, up) in state.collections.iter().zip(&updated) {
            let href = format!("{}/opds", c.base);
            nav_entry(&mut x, &format!("urn:libkeeper:collection:{}", c.id), &c.name, &href, NAV_TYPE, &c.name, up)?;
        }
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), NAV_TYPE))
}

fn base_url(headers: &HeaderMap) -> String {
    let host = headers.get(header::HOST).and_then(|v| v.to_str().ok()).unwrap_or("localhost");
    let host: String = host.chars().filter(|c| c.is_ascii_alphanumeric() || ".-:[]".contains(*c)).collect();
    let proto = match headers.get("x-forwarded-proto").and_then(|v| v.to_str().ok()) {
        Some("https") => "https",
        _ => "http",
    };
    format!("{proto}://{host}")
}

pub async fn opensearch(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let c = ctx(&state, &headers).await?;
    let base = base_url(&headers);
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        x.start("OpenSearchDescription", &[("xmlns", "http://a9.com/-/spec/opensearch/1.1/")])?;
        x.text("ShortName", &[], &c.title)?;
        x.text("Description", &[], c.lang.t("web.search_placeholder"))?;
        x.text("InputEncoding", &[], "UTF-8")?;
        x.text("OutputEncoding", &[], "UTF-8")?;
        let template = format!("{base}{}/opds/search?q={{searchTerms}}", state.base);
        x.empty("Url", &[("type", ACQ_TYPE), ("template", &template)])?;
        x.empty("Url", &[("type", "application/atom+xml"), ("template", &template)])?;
        x.end("OpenSearchDescription")
    })()
    .map_err(io_err)?;
    let mut r = x.finish().into_response();
    r.headers_mut()
        .insert(header::CONTENT_TYPE, HeaderValue::from_static("application/opensearchdescription+xml;charset=utf-8"));
    Ok(r)
}

/// Extra per-book data for acquisition entries.
struct Extra {
    annotation: HashMap<i64, String>,
    authors: HashMap<i64, Vec<(i64, String)>>,
    genres: HashMap<i64, Vec<String>>,
    /// The converter is configured: offer converted formats too.
    convert: bool,
}

fn load_extra(conn: &Connection, ids: &[i64]) -> anyhow::Result<Extra> {
    let mut e = Extra { annotation: HashMap::new(), authors: HashMap::new(), genres: HashMap::new(), convert: false };
    if ids.is_empty() {
        return Ok(e);
    }
    let list = ids.iter().map(i64::to_string).collect::<Vec<_>>().join(",");
    let mut s = conn.prepare(&format!(
        "SELECT id, annotation FROM books WHERE id IN ({list}) AND annotation IS NOT NULL AND annotation <> ''"
    ))?;
    for r in s.query_map([], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?)))? {
        let (id, a) = r?;
        e.annotation.insert(id, a);
    }
    let mut s = conn.prepare(&format!(
        "SELECT ba.book_id, a.id, a.name FROM book_authors ba JOIN authors a ON a.id = ba.author_id \
         WHERE ba.book_id IN ({list}) ORDER BY ba.book_id, ba.position"
    ))?;
    for r in s.query_map([], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, i64>(1)?, r.get::<_, String>(2)?)))? {
        let (b, a, n) = r?;
        e.authors.entry(b).or_default().push((a, n));
    }
    let mut s = conn.prepare(&format!("SELECT book_id, genre FROM book_genres WHERE book_id IN ({list}) ORDER BY genre"))?;
    for r in s.query_map([], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?)))? {
        let (b, g) = r?;
        e.genres.entry(b).or_default().push(g);
    }
    Ok(e)
}

fn book_entry(x: &mut Xml, b: &BookRow, extra: &Extra, feed_updated: &str, lang: Lang) -> XmlResult {
    x.start("entry", &[])?;
    let mut title = b.title.clone();
    if let Some(s) = b.series.as_deref().filter(|s| !s.is_empty()) {
        match b.series_number {
            Some(n) => title.push_str(&format!(" ({s} #{n})")),
            None => title.push_str(&format!(" ({s})")),
        }
    }
    x.text("title", &[], &title)?;
    x.text("id", &[], &format!("urn:libkeeper:book:{}", b.id))?;
    let updated = b
        .added_date
        .as_deref()
        .or(b.lib_date.as_deref())
        .filter(|d| d.len() == 10)
        .map(|d| atom_time(Some(d)))
        .unwrap_or_else(|| feed_updated.to_owned());
    x.text("updated", &[], &updated)?;
    match extra.authors.get(&b.id) {
        Some(list) if !list.is_empty() => {
            for (aid, name) in list {
                x.start("author", &[])?;
                x.text("name", &[], name)?;
                x.text("uri", &[], &format!("/opds/author/{aid}"))?;
                x.end("author")?;
            }
        }
        _ => {
            if let Some(a) = b.author.as_deref().filter(|a| !a.is_empty()) {
                x.start("author", &[])?;
                x.text("name", &[], a)?;
                x.end("author")?;
            }
        }
    }
    if let Some(l) = b.language.as_deref().filter(|l| !l.is_empty()) {
        x.text("dc:language", &[], l)?;
    }
    if let Some(y) = b.year {
        x.text("dc:issued", &[], &y.to_string())?;
    }
    for g in extra.genres.get(&b.id).into_iter().flatten() {
        x.empty("category", &[("term", g), ("label", &genres::display(g, lang))])?;
    }
    if let Some(a) = extra.annotation.get(&b.id) {
        x.text("summary", &[("type", "text")], a)?;
    }
    x.link("alternate", "text/html", &format!("/book/{}", b.id))?;
    // The cover is extracted on request (404 when the book has none); its type is unknown here.
    let cover = format!("/books/{}/cover", b.id);
    x.empty("link", &[("rel", "http://opds-spec.org/image"), ("href", &cover)])?;
    x.empty("link", &[("rel", "http://opds-spec.org/image/thumbnail"), ("href", &cover)])?;
    // One acquisition link per file format of the book (docs/schema.md "Formats").
    for f in &b.formats {
        let href = crate::api::download_url(b.id, f, &b.format);
        x.link("http://opds-spec.org/acquisition/open-access", crate::formats::opds_mime(f), &href)?;
        if f == "fb2" {
            x.link(
                "http://opds-spec.org/acquisition/open-access",
                "application/fb2+zip",
                &format!("/api/books/{}/download?format=zip", b.id),
            )?;
        }
    }
    // Formats the built-in converter makes from the book's EPUB or FB2 (KEPUB for Kobo, AZW3 /
    // MOBI for Kindle), after the book's own files so readers pick those first.
    if extra.convert {
        for t in crate::convert::offered(&b.formats) {
            x.empty(
                "link",
                &[
                    ("rel", "http://opds-spec.org/acquisition/open-access"),
                    ("type", t.mime),
                    ("href", &format!("/api/books/{}/convert/{}", b.id, t.name)),
                    ("title", t.label),
                ],
            )?;
        }
    }
    for (aid, name) in extra.authors.get(&b.id).into_iter().flatten() {
        x.empty("link", &[("rel", "related"), ("type", ACQ_TYPE), ("href", &format!("/opds/author/{aid}")), ("title", name)])?;
    }
    x.end("entry")
}

/// Render an acquisition feed for a book query; `self_base` is the URL without `after`.
async fn acquisition(
    state: &AppState,
    headers: &HeaderMap,
    id: &str,
    title: &str,
    self_base: &str,
    params: BookParams,
) -> AppResult<Response> {
    let c = ctx(state, headers).await?;
    let page = crate::api::prepare_page(state, &params).await?;
    let convert = state.converter.is_some();
    let (bp, extra): (BookPage, Extra) = state
        .pool
        .run(move |conn| {
            let fts = crate::db::fts_valid(conn)?;
            let bp = query::query_books(conn, &page, fts, false)?;
            let ids: Vec<i64> = bp.books.iter().map(|b| b.id).collect();
            let mut extra = load_extra(conn, &ids)?;
            extra.convert = convert;
            Ok((bp, extra))
        })
        .await?;
    let sep = if self_base.contains('?') { '&' } else { '?' };
    let self_href = match &params.after {
        Some(a) => format!("{self_base}{sep}after={}", enc(a)),
        None => self_base.to_owned(),
    };
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id, title, updated: &c.updated, self_href: &self_href, kind: ACQ_TYPE })?;
        if let Some(next) = &bp.next {
            x.link("next", ACQ_TYPE, &format!("{self_base}{sep}after={}", enc(next)))?;
        }
        for b in &bp.books {
            book_entry(&mut x, b, &extra, &c.updated, c.lang)?;
        }
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), ACQ_TYPE))
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct OpdsParams {
    pub q: Option<String>,
    pub after: Option<String>,
    pub prefix: Option<String>,
    pub name: Option<String>,
}

fn base_params(sort: &str, after: Option<String>) -> BookParams {
    BookParams {
        sort: Some(sort.into()),
        hide_dups: Some("1".into()),
        limit: Some(PAGE_SIZE.into()),
        after,
        ..Default::default()
    }
}

pub async fn search(State(state): State<AppState>, headers: HeaderMap, Query(p): Query<OpdsParams>) -> AppResult<Response> {
    let q = p.q.unwrap_or_default();
    let mut params = base_params("title", p.after);
    params.q = Some(q.clone());
    let base = format!("/opds/search?q={}", enc(&q));
    let title = format!("{}: {q}", Lang::from_headers(&headers).t("web.search"));
    acquisition(&state, &headers, &format!("urn:libkeeper:search:{}", enc(&q)), &title, &base, params).await
}

pub async fn new_arrivals(State(state): State<AppState>, headers: HeaderMap, Query(p): Query<OpdsParams>) -> AppResult<Response> {
    // added_date DESC, id DESC (books without added_date last).
    let mut params = base_params("new", p.after);
    params.order = Some("desc".into());
    let title = Lang::from_headers(&headers).t("web.new_arrivals");
    acquisition(&state, &headers, "urn:libkeeper:new", title, "/opds/new", params).await
}

pub async fn author_books(
    State(state): State<AppState>,
    headers: HeaderMap,
    Path(id): Path<i64>,
    Query(p): Query<OpdsParams>,
) -> AppResult<Response> {
    let name: Option<String> = state
        .pool
        .run(move |c| {
            use rusqlite::OptionalExtension;
            Ok(c.query_row("SELECT name FROM authors WHERE id = ?1", [id], |r| r.get(0)).optional()?)
        })
        .await?;
    let name = name.ok_or_else(AppError::not_found)?;
    let mut params = base_params("title", p.after);
    params.author_id = Some(id.to_string());
    acquisition(&state, &headers, &format!("urn:libkeeper:author:{id}"), &name, &format!("/opds/author/{id}"), params).await
}

pub async fn genre_books(
    State(state): State<AppState>,
    headers: HeaderMap,
    Path(code): Path<String>,
    Query(p): Query<OpdsParams>,
) -> AppResult<Response> {
    let mut params = base_params("author", p.after);
    params.genre_code = Some(code.clone());
    let base = format!("/opds/genre/{}", enc(&code));
    let title = genres::display(&code, Lang::from_headers(&headers));
    acquisition(&state, &headers, &format!("urn:libkeeper:genre:{}", enc(&code)), &title, &base, params).await
}

pub async fn series_books(State(state): State<AppState>, headers: HeaderMap, Query(p): Query<OpdsParams>) -> AppResult<Response> {
    let name = p.name.unwrap_or_default();
    if name.trim().is_empty() {
        return Err(AppError::bad_request("name is required"));
    }
    let mut params = base_params("series", p.after);
    params.series_exact = Some(name.clone());
    let base = format!("/opds/series/books?name={}", enc(&name));
    acquisition(&state, &headers, &format!("urn:libkeeper:series:{}", enc(&name)), &name, &base, params).await
}

pub async fn genres(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let c = ctx(&state, &headers).await?;
    let cache = state.facets.clone();
    let f = state.pool.run(move |conn| cache.get_or_load(conn)).await?;
    let title = c.lang.t("web.by_genre");
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id: "urn:libkeeper:genres", title, updated: &c.updated, self_href: "/opds/genres", kind: NAV_TYPE })?;
        let items: Vec<(String, i64)> = f.genres.iter().map(|g| (g.value.clone(), g.count)).collect();
        for (cat, group) in genres::grouped(&items, c.lang, c.lang.t("web.genre_other")) {
            if let Some(key) = group.first().and_then(|(code, _)| genres::category_key(code)) {
                let label = c.lang.tf("web.genre_all_in", &[&cat]);
                nav_entry(
                    &mut x,
                    &format!("urn:libkeeper:genre:{}", enc(&key)),
                    &label,
                    &format!("/opds/genre/{}", enc(&key)),
                    ACQ_TYPE,
                    &label,
                    &c.updated,
                )?;
            }
            for (code, count) in group {
                nav_entry(
                    &mut x,
                    &format!("urn:libkeeper:genre:{}", enc(code)),
                    &genres::display(code, c.lang),
                    &format!("/opds/genre/{}", enc(code)),
                    ACQ_TYPE,
                    &format!("{cat} · {}", c.lang.tf("web.books_count", &[&count.to_string()])),
                    &c.updated,
                )?;
            }
        }
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), NAV_TYPE))
}

/// Navigation feed: one entry per user group (desktop "Favorites" etc.).
pub async fn groups(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let c = ctx(&state, &headers).await?;
    let list = state.pool.run(crate::api::group_list).await?;
    let title = c.lang.t("web.groups");
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id: "urn:libkeeper:groups", title, updated: &c.updated, self_href: "/opds/groups", kind: NAV_TYPE })?;
        for g in &list {
            nav_entry(
                &mut x,
                &format!("urn:libkeeper:group:{}", g.id),
                &crate::api::group_display_name(g.id, &g.name, c.lang),
                &format!("/opds/group/{}", g.id),
                ACQ_TYPE,
                &c.lang.tf("web.books_count", &[&g.books.to_string()]),
                &c.updated,
            )?;
        }
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), NAV_TYPE))
}

/// Acquisition feed: books of one user group (by title; duplicates are not hidden here,
/// the user put exactly these books in the group).
pub async fn group_books(
    State(state): State<AppState>,
    headers: HeaderMap,
    Path(id): Path<i64>,
    Query(p): Query<OpdsParams>,
) -> AppResult<Response> {
    let name: Option<String> = state
        .pool
        .run(move |c| {
            use rusqlite::OptionalExtension;
            Ok(c.query_row("SELECT name FROM user_groups WHERE id = ?1", [id], |r| r.get(0)).optional()?)
        })
        .await?;
    let name = name.ok_or_else(AppError::not_found)?;
    let title = crate::api::group_display_name(id, &name, Lang::from_headers(&headers));
    let mut params = base_params("title", p.after);
    params.hide_dups = None;
    params.group = Some(id.to_string());
    acquisition(&state, &headers, &format!("urn:libkeeper:group:{id}"), &title, &format!("/opds/group/{id}"), params).await
}

enum DrillKind {
    Authors,
    Series,
}

async fn drill_feed(state: &AppState, headers: &HeaderMap, kind: DrillKind, prefix: String) -> AppResult<Response> {
    let c = ctx(state, headers).await?;
    let l = c.lang;
    let key = crate::search_key::search_key(&prefix);
    let (path, title_key) = match kind {
        DrillKind::Authors => ("/opds/authors", "web.by_author"),
        DrillKind::Series => ("/opds/series", "web.by_series"),
    };
    let k2 = key.clone();
    // (entries: id, title, href, kind, content)
    type Entry = (String, String, String, &'static str, String);
    let entries: Vec<Entry> = state
        .pool
        .run(move |conn| {
            let n = k2.chars().count();
            let mut out: Vec<Entry> = Vec::new();
            match kind {
                DrillKind::Authors => {
                    let push_items = |out: &mut Vec<Entry>, items: Vec<facets::AuthorItem>| {
                        for a in items {
                            out.push((
                                format!("urn:libkeeper:author:{}", a.id),
                                a.name,
                                format!("/opds/author/{}", a.id),
                                ACQ_TYPE,
                                l.tf("web.books_count", &[&a.books.to_string()]),
                            ));
                        }
                    };
                    match facets::author_drill(conn, &k2)? {
                        Drill::Items(items) => push_items(&mut out, items),
                        Drill::Groups(groups) => {
                            for (p, cnt) in groups {
                                if p.chars().count() <= n {
                                    push_items(&mut out, facets::authors_exact(conn, &p)?);
                                } else {
                                    out.push((
                                        format!("urn:libkeeper:authors:{}", enc(&p)),
                                        format!("{p}…"),
                                        format!("/opds/authors?prefix={}", enc(&p)),
                                        NAV_TYPE,
                                        format!("{cnt}"),
                                    ));
                                }
                            }
                        }
                    }
                }
                DrillKind::Series => {
                    let push_items = |out: &mut Vec<Entry>, items: Vec<facets::SeriesItem>| {
                        for s in items {
                            out.push((
                                format!("urn:libkeeper:series:{}", enc(&s.name)),
                                s.name.clone(),
                                format!("/opds/series/books?name={}", enc(&s.name)),
                                ACQ_TYPE,
                                l.tf("web.books_count", &[&s.books.to_string()]),
                            ));
                        }
                    };
                    match facets::series_drill(conn, &k2)? {
                        Drill::Items(items) => push_items(&mut out, items),
                        Drill::Groups(groups) => {
                            for (p, cnt) in groups {
                                if p.chars().count() <= n {
                                    push_items(&mut out, facets::series_exact(conn, &p)?);
                                } else {
                                    out.push((
                                        format!("urn:libkeeper:series-prefix:{}", enc(&p)),
                                        format!("{p}…"),
                                        format!("/opds/series?prefix={}", enc(&p)),
                                        NAV_TYPE,
                                        format!("{cnt}"),
                                    ));
                                }
                            }
                        }
                    }
                }
            }
            Ok(out)
        })
        .await?;
    let self_href = if key.is_empty() { path.to_owned() } else { format!("{path}?prefix={}", enc(&key)) };
    let title = if key.is_empty() { l.t(title_key).to_owned() } else { format!("{}: {key}…", l.t(title_key)) };
    let feed_id = format!("urn:libkeeper:{}:{}", &path[6..], enc(&key));
    let mut x = Xml::new(&state);
    (|| -> XmlResult {
        feed_start(&mut x, &FeedHead { id: &feed_id, title: &title, updated: &c.updated, self_href: &self_href, kind: NAV_TYPE })?;
        for (id, t, href, kind, content) in &entries {
            nav_entry(&mut x, id, t, href, kind, content, &c.updated)?;
        }
        x.end("feed")
    })()
    .map_err(io_err)?;
    Ok(atom_response(x.finish(), NAV_TYPE))
}

pub async fn authors(State(state): State<AppState>, headers: HeaderMap, Query(p): Query<OpdsParams>) -> AppResult<Response> {
    drill_feed(&state, &headers, DrillKind::Authors, p.prefix.unwrap_or_default()).await
}

pub async fn series(State(state): State<AppState>, headers: HeaderMap, Query(p): Query<OpdsParams>) -> AppResult<Response> {
    drill_feed(&state, &headers, DrillKind::Series, p.prefix.unwrap_or_default()).await
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn atom_times() {
        assert_eq!(atom_time(None), "1970-01-01T00:00:00Z");
        assert_eq!(atom_time(Some("2024-05-01")), "2024-05-01T00:00:00Z");
        assert_eq!(atom_time(Some("2024-05-01T10:00:00")), "2024-05-01T10:00:00Z");
        assert_eq!(atom_time(Some("2024-05-01T10:00:00+03:00")), "2024-05-01T10:00:00+03:00");
        assert_eq!(atom_time(Some("2024-05-01T10:00:00.123Z")), "2024-05-01T10:00:00.123Z");
    }
}
