//! Server-rendered HTML UI (maud) with htmx for live filtering and infinite scroll.

use axum::body::Bytes;
use axum::extract::{Path, Query, State};
use axum::http::{header, HeaderMap, HeaderValue, StatusCode};
use axum::response::{Html, IntoResponse, Redirect, Response};
use maud::{html, Markup, PreEscaped, DOCTYPE};
use serde::Deserialize;

use crate::api::{self, BookDetail, GroupItem, MAX_SELECTED};
use crate::auth;
use crate::error::{AppError, AppResult};
use crate::export;
use crate::facets::Facets;
use crate::genres;
use crate::i18n::Lang;
use crate::query::{BookPage, BookParams, BookRow};
use crate::update::{Phase, UpdateStatus};
use crate::AppState;

const HTMX_FILE: &str = "htmx-2.0.4.min.js";

struct PageCtx {
    lang: Lang,
    title: String,
    auth: bool,
    update: bool,
    /// Link prefix of the current collection ("" or `/c/<id>`) and its start page.
    base: String,
    home: String,
    /// (name, start page, current) of every collection when there are several.
    collections: Vec<(String, String, bool)>,
    fulltext: bool,
    also_in: bool,
    /// Books in the export list.
    export: usize,
}

/// Start page of a collection: `/` or `/c/<id>`.
fn home_of(base: &str) -> String {
    if base.is_empty() { "/".to_owned() } else { base.to_owned() }
}

async fn page_ctx(state: &AppState, headers: &HeaderMap) -> AppResult<PageCtx> {
    let title = if state.collections.len() == 1 {
        let s = state.pool.run(crate::db::library_settings).await?;
        state.config.collections.first().and_then(|c| c.name.clone()).or(s.collection_name).unwrap_or_else(|| "LibKeeper".into())
    } else {
        state.collection().name.clone()
    };
    let collections = if state.collections.len() > 1 {
        state
            .collections
            .iter()
            .enumerate()
            .map(|(i, c)| (c.name.clone(), home_of(&c.base), i == state.current && !state.root_alias))
            .collect()
    } else {
        Vec::new()
    };
    Ok(PageCtx {
        lang: Lang::from_headers(headers),
        title,
        auth: state.auth.enabled(),
        update: state.update_enabled(),
        base: state.base.to_string(),
        home: home_of(&state.base),
        collections,
        fulltext: state.fulltext.is_some(),
        also_in: state.insights.available(),
        export: export::read(headers).len(),
    })
}

fn is_htmx(headers: &HeaderMap) -> bool {
    headers.contains_key("hx-request")
}

fn layout(ctx: &PageCtx, page_title: &str, current: &str, body: Markup) -> Markup {
    let l = ctx.lang;
    html! {
        (DOCTYPE)
        html lang=(l.code()) {
            head {
                meta charset="utf-8";
                meta name="viewport" content="width=device-width, initial-scale=1";
                meta name="htmx-config" content=r#"{"includeIndicatorStyles":false,"allowEval":false,"allowScriptTags":false}"#;
                title { (page_title) }
                link rel="stylesheet" href="/static/app.css";
                link rel="search" type="application/opensearchdescription+xml" href={ (ctx.base) "/opds/opensearch.xml" } title=(ctx.title);
                script src={ "/static/" (HTMX_FILE) } defer {}
                script src="/static/app.js" defer {}
                script src="/static/device.js" defer {}
            }
            body {
                header.top {
                    a.brand href=(ctx.home) { (ctx.title) }
                    nav {
                        a href={ (ctx.base) "/groups" } { (l.t("web.groups")) }
                        (export_nav(l, &ctx.base, ctx.export))
                        a href={ (ctx.base) "/opds" } { "OPDS" }
                        @if ctx.update {
                            a href={ (ctx.base) "/update" } title=(l.t("button.update_db_tooltip")) { (l.t("button.update_db")) }
                        }
                        span.langs {
                            @for other in Lang::ALL {
                                @if other == l {
                                    strong { (other.code()) }
                                } @else {
                                    a href={ "/lang/" (other.code()) "?next=" (enc(current)) } title=(other.label()) { (other.code()) }
                                }
                            }
                        }
                        @if ctx.auth {
                            form.inline method="post" action="/logout" {
                                button.link type="submit" { (l.t("web.logout")) }
                            }
                        }
                    }
                }
                @if !ctx.collections.is_empty() {
                    nav.collections aria-label=(l.t("table.collection")) {
                        @for (name, href, current) in &ctx.collections {
                            @if *current {
                                strong aria-current="page" { (name) }
                            } @else {
                                a href=(href) { (name) }
                            }
                        }
                    }
                }
                main { (body) }
            }
        }
    }
}

fn enc(s: &str) -> String {
    percent_encoding::utf8_percent_encode(s, percent_encoding::NON_ALPHANUMERIC).to_string()
}

/// Query string for `params` without `after`/`limit` and empty values.
fn qs(params: &BookParams) -> String {
    let clean = |o: &Option<String>| o.as_deref().map(str::trim).filter(|s| !s.is_empty()).map(str::to_owned);
    let p = BookParams {
        q: clean(&params.q),
        title: clean(&params.title),
        author: clean(&params.author),
        series: clean(&params.series),
        genre: clean(&params.genre),
        genre_code: clean(&params.genre_code),
        language: clean(&params.language),
        lang: clean(&params.lang),
        author_id: clean(&params.author_id),
        series_exact: clean(&params.series_exact),
        year_from: clean(&params.year_from),
        year_to: clean(&params.year_to),
        added_from: clean(&params.added_from),
        added_to: clean(&params.added_to),
        hide_dups: clean(&params.hide_dups),
        read: clean(&params.read),
        rating_min: clean(&params.rating_min),
        group: clean(&params.group),
        format: clean(&params.format),
        annotation: clean(&params.annotation),
        keywords: clean(&params.keywords),
        added_days: clean(&params.added_days),
        lib_rate_min: clean(&params.lib_rate_min),
        folder: clean(&params.folder),
        fulltext: clean(&params.fulltext),
        also_in: clean(&params.also_in),
        sort: clean(&params.sort),
        order: clean(&params.order),
        after: None,
        limit: None,
    };
    serde_urlencoded::to_string(&p).unwrap_or_default()
}

fn with_after(base: &str, path: &str, after: &str) -> String {
    if base.is_empty() {
        format!("{path}?after={}", enc(after))
    } else {
        format!("{path}?{base}&after={}", enc(after))
    }
}

fn val(o: &Option<String>) -> &str {
    o.as_deref().unwrap_or("")
}

/// "★★★☆☆" for a 1..5 rating.
fn stars(n: i64) -> String {
    let n = n.clamp(0, 5) as usize;
    format!("{}{}", "★".repeat(n), "☆".repeat(5 - n))
}

fn filter_form(ctx: &PageCtx, p: &BookParams, facets: &Facets, groups: &[GroupItem]) -> Markup {
    let l = ctx.lang;
    let home = ctx.home.as_str();
    let sort = p.sort.as_deref().unwrap_or("author");
    let order = p.order.as_deref().unwrap_or("asc");
    let more_open = [
        &p.genre, &p.rating_min, &p.group, &p.format, &p.annotation, &p.keywords, &p.added_days,
        &p.lib_rate_min, &p.folder, &p.fulltext, &p.also_in,
    ]
    .iter()
    .any(|o| !val(o).is_empty());
    let genre_items: Vec<(String, i64)> = facets.genres.iter().map(|g| (g.value.clone(), g.count)).collect();
    let sorts = [
        ("author", "table.author"),
        ("title", "table.title"),
        ("genre", "table.genre"),
        ("year", "table.year_publication"),
        ("added", "table.year_added"),
        ("language", "table.language"),
        ("location", "table.location"),
    ];
    html! {
        form #filters action=(home) method="get" role="search"
            hx-get=(home) hx-target="#results" hx-swap="outerHTML" hx-push-url="true" hx-sync="this:replace"
            hx-trigger="input delay:400ms, change, submit" {
            div.searchrow {
                input type="search" name="q" value=(val(&p.q)) placeholder=(l.t("web.search_placeholder"))
                    aria-label=(l.t("web.search")) autofocus;
                button type="submit" { (l.t("web.search")) }
            }
            div.base {
                div.baserow {
                    input type="text" name="title" value=(val(&p.title)) placeholder=(l.t("filter.title")) aria-label=(l.t("filter.title"));
                    input type="text" name="author" value=(val(&p.author)) placeholder=(l.t("filter.author")) aria-label=(l.t("filter.author"));
                    input type="text" name="series" value=(val(&p.series)) placeholder=(l.t("filter.series")) aria-label=(l.t("filter.series"));
                    label.sel {
                        select name="genre_code" aria-label=(l.t("table.genre")) {
                            option value="" { (l.t("filter.genre_all")) }
                            @for (cat, items) in genres::grouped(&genre_items, l, l.t("web.genre_other")) {
                                optgroup label=(cat) {
                                    @if let Some(key) = items.first().and_then(|(code, _)| genres::category_key(code)) {
                                        option value=(key) selected[val(&p.genre_code) == key.as_str()] {
                                            (l.tf("web.genre_all_in", &[&cat]))
                                        }
                                    }
                                    @for (code, count) in items {
                                        option value=(code) selected[val(&p.genre_code) == code.as_str()] {
                                            (genres::display(code, l)) " (" (count) ")"
                                        }
                                    }
                                }
                            }
                        }
                    }
                    label.sel {
                        select name="lang" aria-label=(l.t("table.language")) {
                            option value="" { (l.t("web.all_languages")) }
                            @for g in &facets.languages {
                                option value=(g.value) selected[val(&p.lang) == g.value] { (crate::languages::label(&g.value)) " (" (g.count) ")" }
                            }
                        }
                    }
                }
                div.baserow {
                    input type="number" name="year_from" value=(val(&p.year_from)) inputmode="numeric" placeholder=(l.t("filter.year_pub_from")) aria-label=(l.t("filter.year_pub_from"));
                    input type="number" name="year_to" value=(val(&p.year_to)) inputmode="numeric" placeholder=(l.t("filter.year_pub_to")) aria-label=(l.t("filter.year_pub_to"));
                    input type="number" name="added_from" value=(val(&p.added_from)) inputmode="numeric" placeholder=(l.t("filter.year_added_from")) aria-label=(l.t("filter.year_added_from"));
                    input type="number" name="added_to" value=(val(&p.added_to)) inputmode="numeric" placeholder=(l.t("filter.year_added_to")) aria-label=(l.t("filter.year_added_to"));
                    label.sel {
                        select name="read" aria-label=(l.t("web.read_status")) {
                            option value="" { (l.t("web.read_any")) }
                            option value="1" selected[val(&p.read) == "1"] { (l.t("web.read_yes")) }
                            option value="0" selected[val(&p.read) == "0"] { (l.t("web.unread")) }
                            option value="opened" selected[val(&p.read) == "opened"] { (l.t("filter.read_opened")) }
                        }
                    }
                    label.check title=(l.t("filter.hide_duplicates_tooltip")) { input type="checkbox" name="hide_dups" value="1" checked[!val(&p.hide_dups).is_empty()]; " " (l.t("filter.hide_duplicates")) }
                }
            }
            details.more open[more_open] {
                summary { (l.t("filter.more")) }
                div.grid {
                    label { (l.t("web.genre_text")) input type="text" name="genre" value=(val(&p.genre)); }
                    label { (l.t("web.format"))
                        select name="format" {
                            option value="" { (l.t("web.all_formats")) }
                            @for f in crate::formats::ALL {
                                option value=(f) selected[val(&p.format).eq_ignore_ascii_case(f)] { (f.to_ascii_uppercase()) }
                            }
                        }
                    }
                    label { (l.t("table.year_added"))
                        select name="added_days" {
                            @for (days, key) in [("", "filter.added_any"), ("7", "filter.added_7"), ("30", "filter.added_30"), ("90", "filter.added_90"), ("365", "filter.added_365")] {
                                option value=(days) selected[val(&p.added_days) == days] { (l.t(key)) }
                            }
                        }
                    }
                    @if facets.has_lib_rate || !val(&p.lib_rate_min).is_empty() {
                        label { (l.t("web.lib_rate"))
                            select name="lib_rate_min" {
                                option value="" { (l.t("filter.librate_any")) }
                                @for n in 1..=5i64 {
                                    option value=(n) selected[val(&p.lib_rate_min) == n.to_string()] { (l.tf("filter.librate_min", &[&n.to_string()])) }
                                }
                            }
                        }
                    }
                    @if !facets.folders.is_empty() || !val(&p.folder).is_empty() {
                        label title=(l.t("filter.folder_tooltip")) { (l.t("web.folder"))
                            select name="folder" {
                                option value="" { (l.t("filter.folder_any")) }
                                @for f in &facets.folders {
                                    @let depth = f.value.matches('/').count();
                                    option value=(f.value) selected[val(&p.folder) == f.value] {
                                        (PreEscaped("&nbsp;&nbsp;".repeat(depth))) (f.value.rsplit('/').next().unwrap_or(&f.value)) " (" (f.count) ")"
                                    }
                                }
                            }
                        }
                    }
                    @if ctx.also_in {
                        label title=(l.t("filter.also_tooltip")) { (l.t("table.collection"))
                            select name="also_in" {
                                option value="" { (l.t("filter.also_any")) }
                                option value="1" selected[val(&p.also_in) == "1"] { (l.t("filter.also_yes")) }
                                option value="2" selected[val(&p.also_in) == "2"] { (l.t("filter.also_no")) }
                            }
                        }
                    }
                    label title=(l.t("filter.slow_tooltip")) { (l.t("filter.annotation"))
                        input type="text" name="annotation" value=(val(&p.annotation)) data-slow enterkeyhint="search";
                    }
                    label title=(l.t("filter.slow_tooltip")) { (l.t("filter.keywords"))
                        input type="text" name="keywords" value=(val(&p.keywords)) data-slow enterkeyhint="search";
                    }
                    @if ctx.fulltext || !val(&p.fulltext).is_empty() {
                        label.wide title=(l.t("web.fulltext_tooltip")) { (l.t("filter.fulltext"))
                            input type="search" name="fulltext" value=(val(&p.fulltext)) data-slow enterkeyhint="search";
                        }
                    }
                    label { (l.t("web.rating_min"))
                        select name="rating_min" {
                            option value="" { (l.t("web.rating_any")) }
                            @for n in 1..=5i64 {
                                option value=(n) selected[val(&p.rating_min) == n.to_string()] { (stars(n)) }
                            }
                        }
                    }
                    @if !groups.is_empty() || !val(&p.group).is_empty() {
                        label { (l.t("web.group"))
                            select name="group" {
                                option value="" { (l.t("web.group_all")) }
                                @for g in groups {
                                    option value=(g.id) selected[val(&p.group) == g.id.to_string()] {
                                        (api::group_display_name(g.id, &g.name, l)) " (" (g.books) ")"
                                    }
                                }
                            }
                        }
                    }
                }
            }
            div.optrow {
                label { (l.t("web.sort")) " "
                    select name="sort" {
                        @for (k, label) in sorts {
                            option value=(k) selected[sort == k] { (l.t(label)) }
                        }
                    }
                }
                select name="order" aria-label=(l.t("web.sort")) {
                    option value="asc" selected[order == "asc"] { (l.t("web.order_asc")) }
                    option value="desc" selected[order == "desc"] { (l.t("web.order_desc")) }
                }
                @for hidden in [("author_id", &p.author_id), ("series_exact", &p.series_exact), ("language", &p.language)] {
                    @if !val(hidden.1).is_empty() {
                        input type="hidden" name=(hidden.0) value=(val(hidden.1));
                    }
                }
                a.reset href=(home) { (l.t("web.reset")) }
            }
        }
    }
}

/// "Download .fb2" / "Download .epub" / "Download .pdf" ...
fn download_label(l: Lang, format: &str) -> String {
    match format {
        "fb2" => l.t("web.download").to_owned(),
        "epub" => l.t("web.download_epub").to_owned(),
        other => l.tf("web.download_as", &[crate::formats::extension(other)]),
    }
}

fn rows_markup(l: Lang, base: &str, books: &[BookRow], next: Option<&str>, base_qs: &str) -> Markup {
    let home = home_of(base);
    html! {
        @for b in books {
            tr {
                td.sel { input type="checkbox" name="ids" value=(b.id) aria-label=(l.t("table.select")); }
                td.title {
                    a href={ (base) "/book/" (b.id) } { (b.title) }
                    @if let Some(r) = b.lib_rate {
                        " " small.rate title=(l.t("web.lib_rate")) { (stars(r)) }
                    }
                    @if let Some(s) = b.series.as_deref().filter(|s| !s.is_empty()) {
                        br; small.series { (s) @if let Some(n) = b.series_number { " #" (n) } }
                    }
                }
                td.author { (b.author.as_deref().unwrap_or("")) }
                td.genre.hide-sm title=(b.genre.as_deref().unwrap_or("")) { (genres::display_list(b.genre.as_deref().unwrap_or(""), l)) }
                td.year.num { @if let Some(y) = b.year { (y) } }
                td.added.num.hide-sm { @if let Some(d) = &b.added_date { (d) } }
                td.lang { (b.language.as_deref().unwrap_or("")) }
                td.dl {
                    @for (i, f) in b.formats.iter().enumerate() {
                        @if i > 0 { " · " }
                        a href={ (base) (api::download_url(b.id, f, &b.format)) } title=(download_label(l, f)) download { (f) }
                    }
                }
            }
        }
        @if let Some(next) = next {
            tr.more {
                td colspan="8" {
                    a href=(with_after(base_qs, &home, next))
                      hx-get=(with_after(base_qs, &format!("{base}/rows"), next))
                      hx-trigger="revealed" hx-target="closest tr" hx-swap="outerHTML" {
                        (l.t("web.more"))
                    }
                }
            }
        }
    }
}

fn sort_link(l: Lang, home: &str, p: &BookParams, key: &str, label: &str) -> Markup {
    let cur = p.sort.as_deref().unwrap_or("author");
    let desc = p.order.as_deref() == Some("desc");
    let mut np = p.clone();
    np.sort = Some(key.into());
    np.order = Some(if cur == key && !desc { "desc" } else { "asc" }.into());
    let arrow = if cur == key { if desc { " ▼" } else { " ▲" } } else { "" };
    html! { a href={ (home) "?" (qs(&np)) } { (l.t(label)) (arrow) } }
}

fn results_markup(l: Lang, prefix: &str, p: &BookParams, page: &BookPage, convert: bool) -> Markup {
    let base = qs(p);
    let home = home_of(prefix);
    html! {
        div #results {
            @match page.total {
                Some(t) => p.count { (l.tf("status.books_in_view", &[&t.to_string()])) },
                None => p.count hx-get={ (prefix) "/count?" (base) } hx-trigger="load" hx-swap="outerHTML" { "…" },
            }
            @if page.books.is_empty() {
                p.empty { (l.t("web.no_results")) }
            } @else {
                form #sel method="post" action={ (prefix) "/api/download" } {
                    div.selbar {
                        span #selcount data-template=(l.t("status.selected")) data-max=(MAX_SELECTED)
                            data-too-many=(l.tf("web.too_many_selected", &[&MAX_SELECTED.to_string()])) {
                            (l.tf("status.selected", &["0"]))
                        }
                        button type="submit" #dlsel { (l.t("web.download_selected")) }
                        button type="submit" #addexp formaction={ (prefix) "/export/add" } hx-post={ (prefix) "/export/add" }
                            hx-target="#exportnav" hx-swap="outerHTML" { (l.t("web.export_add")) }
                        (device_markup(l, prefix, None, convert))
                    }
                    div.tablewrap {
                        table.books {
                            thead { tr {
                                th.sel { input type="checkbox" #selall aria-label=(l.t("table.select")); }
                                th { (sort_link(l, &home, p, "title", "table.title")) }
                                th { (sort_link(l, &home, p, "author", "table.author")) }
                                th.hide-sm { (sort_link(l, &home, p, "genre", "table.genre")) }
                                th { (sort_link(l, &home, p, "year", "table.year_publication")) }
                                th.hide-sm { (sort_link(l, &home, p, "added", "table.year_added")) }
                                th { (sort_link(l, &home, p, "language", "table.language")) }
                                th {}
                            } }
                            tbody #rows { (rows_markup(l, prefix, &page.books, page.next.as_deref(), &base)) }
                        }
                    }
                }
            }
        }
    }
}

fn html_response(m: Markup) -> Response {
    let mut r = Html(m.into_string()).into_response();
    r.headers_mut().insert(header::VARY, HeaderValue::from_static("HX-Request, Cookie, Accept-Language"));
    r
}

pub async fn index(State(state): State<AppState>, headers: HeaderMap, Query(params): Query<BookParams>) -> AppResult<Response> {
    let ctx = page_ctx(&state, &headers).await?;
    // The count is loaded lazily (/count) so the first rows appear without waiting for it.
    let page = api::fetch_page(&state, &params, false).await?;
    if is_htmx(&headers) && headers.get("hx-target").and_then(|v| v.to_str().ok()) == Some("results") {
        return Ok(html_response(results_markup(ctx.lang, &ctx.base, &params, &page, state.converter.is_some())));
    }
    let cache = state.facets.clone();
    let (facets, groups) = state.pool.run(move |c| Ok((cache.get_or_load(c)?, api::group_list(c)?))).await?;
    let current = format!("{}?{}", ctx.home, qs(&params));
    let body = html! {
        (filter_form(&ctx, &params, &facets, &groups))
        (results_markup(ctx.lang, &ctx.base, &params, &page, state.converter.is_some()))
    };
    Ok(html_response(layout(&ctx, &ctx.title, &current, body)))
}

pub async fn rows(State(state): State<AppState>, headers: HeaderMap, Query(params): Query<BookParams>) -> AppResult<Response> {
    let lang = Lang::from_headers(&headers);
    let page = api::fetch_page(&state, &params, false).await?;
    Ok(html_response(rows_markup(lang, &state.base, &page.books, page.next.as_deref(), &qs(&params))))
}

pub async fn count(State(state): State<AppState>, headers: HeaderMap, Query(params): Query<BookParams>) -> AppResult<Response> {
    let lang = Lang::from_headers(&headers);
    let page = api::prepare_page(&state, &params).await?;
    let n = state
        .pool
        .run(move |c| {
            let fts = crate::db::fts_valid(c)?;
            crate::query::count_books(c, &page.filter, fts)
        })
        .await?;
    Ok(html_response(html! { p.count { (lang.tf("status.books_in_view", &[&n.to_string()])) } }))
}

fn human_size(n: i64) -> String {
    if n >= 1024 * 1024 {
        format!("{:.1} MiB", n as f64 / 1048576.0)
    } else if n >= 1024 {
        format!("{} KiB", n / 1024)
    } else {
        format!("{n} B")
    }
}

/// Converted downloads and Send to Kindle offered on a book page.
struct Extras<'a> {
    convert: bool,
    /// The configured Kindle addresses (None = Send to Kindle is off).
    kindle: Option<&'a [String]>,
}

fn kindle_note(l: Lang, result: &Result<String, AppError>) -> Markup {
    match result {
        Ok(address) => html! { span.ok { (l.tf("web.kindle_sent", &[address])) } },
        Err(e) => html! { span.error { (l.tf("web.kindle_failed", &[&e.message])) } },
    }
}

/// Amazon's Send to Kindle page (upload from the browser instead of e-mail).
const KINDLE_UPLOAD_URL: &str = "https://www.amazon.com/sendtokindle";

fn detail_markup(l: Lang, base: &str, d: &BookDetail, extras: &Extras) -> Markup {
    let home = home_of(base);
    let formats: Vec<String> = d.files.iter().map(|f| f.format.clone()).collect();
    let targets = if extras.convert { crate::convert::offered(&formats) } else { Vec::new() };
    let kindle = extras
        .kindle
        .filter(|_| formats.iter().any(|f| api::KINDLE_SOURCES.contains(&f.as_str())));
    let b = &d.row;
    // `.fb2.zip` is offered for the (first) FB2 file of the book.
    let fb2_zip = d.files.iter().position(|f| f.format == "fb2");
    html! {
        article.book {
            p { a href=(home) { "← " (l.t("web.back")) } }
            // Hidden by app.js when the book has no cover (404).
            img.cover src=(d.cover_url) alt=(l.t("web.cover")) decoding="async";
            h1 { (b.title) }
            p.authors {
                @for (i, a) in d.authors.iter().enumerate() {
                    @if i > 0 { ", " }
                    a href={ (home) "?author_id=" (a.id) } { (a.name) }
                }
                @if d.authors.is_empty() { (b.author.as_deref().unwrap_or("")) }
            }
            p.actions {
                @for (i, f) in d.files.iter().enumerate() {
                    @if i > 0 { " " }
                    a.button href=(f.download_url) download title=(f.size.map(human_size).unwrap_or_default()) {
                        (download_label(l, &f.format))
                    }
                    @if fb2_zip == Some(i) {
                        " "
                        a.button href={ (base) "/api/books/" (b.id) "/download?format=zip" } download { (l.t("web.download_zip")) }
                    }
                }
                @if let Some(url) = &d.librusec_url {
                    " "
                    a.librusec href=(url) rel="noopener noreferrer" target="_blank" { (l.t("web.librusec")) }
                }
            }
            @if !targets.is_empty() {
                p.actions.convert title=(l.t("web.convert_hint")) {
                    span.label { (l.t("web.convert")) }
                    @for t in &targets {
                        " "
                        a.button href={ (base) "/api/books/" (b.id) "/convert/" (t.name) } download { (t.label) }
                    }
                }
            }
            (device_markup(l, base, Some(b.id), extras.convert))
            form.export-add method="post" action={ (base) "/export/add" } hx-post={ (base) "/export/add" }
                hx-target="#exportnav" hx-swap="outerHTML" data-added={ "✓ " (l.t("web.export_added")) } {
                input type="hidden" name="ids" value=(b.id);
                button type="submit" { (l.t("web.export_add")) }
            }
            @if extras.convert && crate::convert::source_format(&formats).is_some() {
                p.actions.kindle-upload title=(l.t("web.kindle_upload_hint")) {
                    a.button href={ (base) "/api/books/" (b.id) "/convert/kindle" } download { (l.t("web.kindle_epub")) }
                    " → "
                    a href=(KINDLE_UPLOAD_URL) rel="noopener noreferrer" target="_blank" { (l.t("web.kindle_upload")) }
                }
            }
            @if let Some(addresses) = kindle {
                form.kindle method="post" action={ (base) "/book/" (b.id) "/kindle" }
                    hx-post={ (base) "/book/" (b.id) "/kindle" } hx-target="find output" hx-disabled-elt="find button" {
                    @if addresses.len() > 1 {
                        select name="to" aria-label=(l.t("kindle.address")) {
                            @for (i, a) in addresses.iter().enumerate() { option value=(i) { (a) } }
                        }
                        " "
                    }
                    button type="submit" { (l.t("kindle.send")) }
                    " "
                    output { }
                    span.htmx-indicator { (l.t("web.sending")) }
                }
            }
            @if d.user.is_some() || !d.groups.is_empty() {
                dl.user {
                    @if let Some(u) = &d.user {
                        @if u.rating > 0 {
                            dt { (l.t("web.my_rating")) }
                            dd.rating title=(format!("{}/5", u.rating)) { (stars(u.rating)) }
                        }
                        @if u.read {
                            dt { (l.t("web.read_status")) }
                            dd.read { @match u.read_date.as_deref() { Some(date) => (l.tf("web.read_on", &[date])), None => (l.t("web.read_yes")) } }
                        }
                    }
                    @if !d.groups.is_empty() {
                        dt { (l.t("web.groups")) }
                        dd.groups {
                            @for (i, g) in d.groups.iter().enumerate() {
                                @if i > 0 { ", " }
                                a href={ (home) "?group=" (g.id) } { (api::group_display_name(g.id, &g.name, l)) }
                            }
                        }
                    }
                }
                @if let Some(r) = d.user.as_ref().and_then(|u| u.review.as_deref()) {
                    h2 { (l.t("web.review")) }
                    p.review { (r) }
                }
            }
            dl {
                @if let Some(s) = b.series.as_deref().filter(|s| !s.is_empty()) {
                    dt { (l.t("web.series")) }
                    dd { a href={ (home) "?sort=series&series_exact=" (enc(s)) } { (s) } @if let Some(n) = b.series_number { " #" (n) } }
                }
                @if !d.genres.is_empty() {
                    dt { (l.t("table.genre")) }
                    dd { @for (i, g) in d.genres.iter().enumerate() { @if i > 0 { ", " } a href={ (home) "?genre_code=" (enc(g)) } title=(g) { (genres::display(g, l)) } } }
                }
                @if let Some(y) = b.year { dt { (l.t("table.year_publication")) } dd { (y) } }
                @if let Some(ad) = &b.added_date { dt { (l.t("table.year_added")) } dd.added { (ad) } }
                @if let Some(r) = b.lib_rate { dt { (l.t("web.lib_rate")) } dd.rate title=(format!("{r}/5")) { (stars(r)) } }
                dt { (l.t("web.format")) }
                dd.format {
                    @for (i, f) in d.files.iter().enumerate() {
                        @if i > 0 { " · " }
                        a href=(f.download_url) download { (f.format.to_ascii_uppercase()) }
                    }
                    @if d.files.is_empty() { (b.format) }
                }
                @if let Some(n) = b.page_count.or_else(|| d.files.iter().find_map(|f| f.page_count)) {
                    dt { (l.t("web.pages")) } dd.pages { (n) }
                }
                @if let Some(x) = b.language.as_deref().filter(|s| !s.is_empty()) { dt { (l.t("table.language")) } dd { (x) } }
                @if let Some(n) = b.size { dt { (l.t("web.size")) } dd { (human_size(n)) } }
                @if let Some(k) = d.keywords.as_deref().filter(|s| !s.is_empty()) { dt { (l.t("web.keywords")) } dd { (k) } }
                @if let Some(dup) = b.duplicate_of { dt { (l.t("web.duplicate_of")) } dd { a href={ (base) "/book/" (dup) } { "#" (dup) } } }
                dt { (l.t("table.location")) } dd.loc { (d.location) }
            }
            @if let Some(a) = d.annotation.as_deref().filter(|s| !s.is_empty()) {
                h2 { (l.t("web.annotation")) }
                p.annotation { (a) }
            }
        }
    }
}

pub async fn book_page(State(state): State<AppState>, headers: HeaderMap, Path(id): Path<i64>) -> AppResult<Response> {
    let ctx = page_ctx(&state, &headers).await?;
    let d = state.pool.run(move |c| api::load_detail(c, id)).await?;
    match d {
        // Another format of a book: show the book itself.
        Some((d, _)) if d.format_of.is_some_and(|p| d.files.iter().any(|f| f.id == p)) => {
            Ok(Redirect::to(&format!("{}/book/{}", ctx.base, d.format_of.unwrap_or(id))).into_response())
        }
        Some((mut d, _)) => {
            api::prefix_detail(&mut d, &ctx.base);
            let title = format!("{} — {}", d.row.title, ctx.title);
            let current = format!("{}/book/{id}", ctx.base);
            Ok(html_response(layout(&ctx, &title, &current, detail_markup(ctx.lang, &ctx.base, &d, &extras(&state)))))
        }
        None => {
            let body = html! { h1 { (ctx.lang.t("web.not_found")) } p { a href=(ctx.home) { (ctx.lang.t("web.back")) } } };
            let mut r = html_response(layout(&ctx, ctx.lang.t("web.not_found"), &ctx.home, body));
            *r.status_mut() = StatusCode::NOT_FOUND;
            Ok(r)
        }
    }
}

/// `/groups`: the user's groups (desktop app) with book counts.
pub async fn groups_page(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let ctx = page_ctx(&state, &headers).await?;
    let l = ctx.lang;
    let groups = state.pool.run(api::group_list).await?;
    let body = html! {
        h1 { (l.t("web.groups")) }
        @if groups.is_empty() {
            p.empty { (l.t("web.no_groups")) }
        } @else {
            ul.groups {
                @for g in &groups {
                    li {
                        a href={ (ctx.home) "?group=" (g.id) } { (api::group_display_name(g.id, &g.name, l)) }
                        " " small.count { "(" (g.books) ")" }
                    }
                }
            }
        }
    };
    let current = format!("{}/groups", ctx.base);
    Ok(html_response(layout(&ctx, l.t("web.groups"), &current, body)))
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct NextParam {
    pub next: Option<String>,
}

/// The login page tells nothing about the server: no library name, collections, menu or scripts;
/// only the password form.
fn login_markup(l: Lang, next: &str, error: bool) -> Markup {
    html! {
        (DOCTYPE)
        html lang=(l.code()) {
            head {
                meta charset="utf-8";
                meta name="viewport" content="width=device-width, initial-scale=1";
                meta name="robots" content="noindex";
                title { (l.t("web.login")) }
                link rel="stylesheet" href="/static/app.css";
            }
            body {
                main {
                    form.login method="post" action="/login" {
                        @if error { p.error { (l.t("web.wrong_password")) } }
                        input type="hidden" name="next" value=(next);
                        label { (l.t("web.password")) input type="password" name="password" autocomplete="current-password" autofocus required; }
                        button type="submit" { (l.t("web.login")) }
                    }
                }
            }
        }
    }
}

pub async fn login_form(headers: HeaderMap, Query(p): Query<NextParam>) -> Response {
    html_response(login_markup(Lang::from_headers(&headers), &auth::safe_next(p.next.as_deref()), false))
}

#[derive(Deserialize)]
pub struct LoginForm {
    pub password: String,
    #[serde(default)]
    pub next: Option<String>,
}

pub async fn login(
    State(state): State<AppState>,
    headers: HeaderMap,
    req_ext: axum::http::Extensions,
    axum::Form(f): axum::Form<LoginForm>,
) -> AppResult<Response> {
    let ip = state.auth.client_ip(&req_ext, &headers);
    if state.auth.rate_limited(ip) {
        return Ok(auth::too_many());
    }
    let next = auth::safe_next(f.next.as_deref());
    if !state.auth.enabled() {
        return Ok(Redirect::to(&next).into_response());
    }
    if state.auth.check_password(&f.password) {
        let token = state.auth.new_session();
        let mut r = Redirect::to(&next).into_response();
        r.headers_mut().insert(
            header::SET_COOKIE,
            HeaderValue::from_str(&auth::session_cookie(&token)).expect("cookie is ascii"),
        );
        Ok(r)
    } else {
        state.auth.record_failure(ip);
        let mut r = html_response(login_markup(Lang::from_headers(&headers), &next, true));
        *r.status_mut() = StatusCode::UNAUTHORIZED;
        Ok(r)
    }
}

pub async fn logout(State(state): State<AppState>, headers: HeaderMap) -> Response {
    if let Some(tok) = auth::cookie(&headers, auth::SESSION_COOKIE) {
        state.auth.end_session(&tok);
    }
    let target = if state.auth.enabled() { "/login" } else { "/" };
    let mut r = Redirect::to(target).into_response();
    r.headers_mut().insert(
        header::SET_COOKIE,
        HeaderValue::from_str(&auth::clear_session_cookie()).expect("cookie is ascii"),
    );
    r
}

pub async fn set_lang(Path(code): Path<String>, Query(p): Query<NextParam>) -> Response {
    let next = auth::safe_next(p.next.as_deref());
    let mut r = Redirect::to(&next).into_response();
    if let Some(l) = Lang::from_code(&code) {
        let c = format!("ui_lang={}; Path=/; Max-Age=31536000; SameSite=Lax", l.code());
        r.headers_mut().insert(header::SET_COOKIE, HeaderValue::from_str(&c).expect("ascii"));
    }
    r
}

fn update_status_markup(l: Lang, base: &str, st: &UpdateStatus, note: Option<&str>) -> Markup {
    let running = st.phase == Phase::Running;
    let status_url = format!("{base}/update/status");
    html! {
        div #update-status hx-get=[running.then_some(status_url.as_str())] hx-trigger=[running.then_some("every 1s")] hx-swap="outerHTML" {
            @if let Some(n) = note { p.error { (n) } }
            @match st.phase {
                Phase::Idle => p { (l.t("web.update_idle")) },
                Phase::Running => {
                    p { (l.t("message.scan_running")) }
                    @if st.total > 0 {
                        progress max=(st.total) value=(st.processed) {}
                        p { (l.tf("web.scan_progress", &[&st.processed.to_string(), &st.total.to_string()])) }
                    } @else {
                        progress {}
                    }
                }
                Phase::Done => {
                    @if let Some(d) = &st.done {
                        p.ok { (l.tf("message.db_updated", &[&d.books.to_string(), &d.files.to_string(), &d.removed.to_string()])) }
                    } @else {
                        p.ok { (l.t("status.ready")) }
                    }
                }
                Phase::Failed => {
                    p.error { (l.tf("web.update_failed", &[&st.exit_code.map(|c| c.to_string()).unwrap_or_else(|| "?".into())])) }
                    @if let Some(e) = &st.error { p.error { (e) } }
                }
            }
            @if st.warning_count > 0 {
                details {
                    summary { (l.t("web.warnings")) " (" (st.warning_count) ")" }
                    ul.warnings { @for w in &st.warnings { li { (w) } } }
                }
            }
            @if !st.messages.is_empty() && st.phase != Phase::Running {
                pre.messages { @for m in &st.messages { (m) "\n" } }
            }
        }
    }
}

pub async fn update_page(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let ctx = page_ctx(&state, &headers).await?;
    let l = ctx.lang;
    let st = state.update.status();
    let body = html! {
        h1 { (l.t("dialog.update_db")) }
        @if !ctx.update {
            p.error { (l.t("web.update_disabled")) }
        } @else {
            p { (l.t("button.update_db_tooltip")) }
            form method="post" action={ (ctx.base) "/update" } hx-post={ (ctx.base) "/update" } hx-target="#update-status" hx-swap="outerHTML" {
                label.check { input type="checkbox" name="retry_failed" value="1"; " " (l.t("update.retry_failed")) }
                label.check { input type="checkbox" name="remove_missing" value="1"; " " (l.t("update.remove_missing")) }
                button type="submit" { (l.t("web.update_start")) }
            }
            (update_status_markup(l, &ctx.base, &st, None))
        }
    };
    let current = format!("{}/update", ctx.base);
    Ok(html_response(layout(&ctx, l.t("dialog.update_db"), &current, body)))
}

pub async fn update_post(State(state): State<AppState>, headers: HeaderMap, body: Bytes) -> AppResult<Response> {
    let l = Lang::from_headers(&headers);
    let result = api::start_update(&state, api::update_options(&body));
    if !is_htmx(&headers) {
        return match result {
            Ok(()) => Ok(Redirect::to(&format!("{}/update", state.base)).into_response()),
            Err(e) => Err(e),
        };
    }
    let note = match &result {
        Ok(()) => None,
        Err(e) if e.status == StatusCode::CONFLICT => Some(l.t("web.update_running")),
        Err(_) => Some(l.t("web.update_disabled")),
    };
    Ok(html_response(update_status_markup(l, &state.base, &state.update.status(), note)))
}

/// "Copy to reader": copies books to an e-reader connected to the viewer's computer, through
/// Chrome/Edge's File System Access API (static/device.js, which shows it where that works).
/// `book`: the book page's book; None = the books selected in the list.
fn device_markup(l: Lang, base: &str, book: Option<i64>, convert: bool) -> Markup {
    let keys = [
        ("change", "web.device_change"),
        ("pick_hint", "web.device_pick_hint"),
        ("kind", "web.device_kind"),
        ("other", "web.device_other"),
        ("copying", "web.device_copying"),
        ("done", "web.device_done"),
        ("skipped", "web.device_skipped"),
        ("failed", "web.device_failed"),
        ("gone", "web.device_gone"),
        ("select", "web.device_select"),
        ("need_https", "web.device_need_https"),
        ("need_browser", "web.device_need_browser"),
    ];
    let msgs: serde_json::Map<String, serde_json::Value> =
        keys.iter().map(|(k, key)| (k.to_string(), l.t(key).into())).collect();
    let msgs = serde_json::Value::Object(msgs).to_string();
    html! {
        span.device hidden data-base=(base) data-book=[book] data-convert=[convert.then_some("1")] data-msgs=(msgs) {
            button type="button" .device-copy title=(l.t("web.device_pick_hint")) { (l.t("web.device_copy")) }
            " "
            span.device-target {}
            " "
            output {}
            span.device-hint {}
        }
    }
}

fn extras(state: &AppState) -> Extras<'_> {
    Extras { convert: state.converter.is_some(), kindle: state.kindle.as_ref().map(|k| k.addresses()) }
}

/// `POST /book/{id}/kindle` from the book page: a status line for htmx, else the book page with it.
pub async fn kindle_post(
    State(state): State<AppState>,
    headers: HeaderMap,
    Path(id): Path<i64>,
    body: Bytes,
) -> AppResult<Response> {
    let l = Lang::from_headers(&headers);
    let p: api::KindleParams = serde_urlencoded::from_bytes(&body).map_err(AppError::bad_request)?;
    let result = api::kindle_send(&state, id, p.to).await;
    if is_htmx(&headers) {
        return Ok(html_response(kindle_note(l, &result)));
    }
    let ctx = page_ctx(&state, &headers).await?;
    let back = format!("{}/book/{id}", ctx.base);
    let body = html! { p.kindle { (kindle_note(l, &result)) } p { a href=(back) { "← " (l.t("web.back")) } } };
    Ok(html_response(layout(&ctx, &l.t("kindle.send"), &back, body)))
}

pub async fn update_fragment(State(state): State<AppState>, headers: HeaderMap) -> Response {
    html_response(update_status_markup(Lang::from_headers(&headers), &state.base, &state.update.status(), None))
}

pub async fn static_file(Path(file): Path<String>) -> Result<Response, AppError> {
    let (body, mime, cache): (&'static [u8], &str, &str) = match file.as_str() {
        HTMX_FILE => (include_bytes!("../static/htmx-2.0.4.min.js"), "text/javascript; charset=utf-8", "public, max-age=31536000, immutable"),
        "app.js" => (include_bytes!("../static/app.js"), "text/javascript; charset=utf-8", "public, max-age=3600"),
        "device.js" => (include_bytes!("../static/device.js"), "text/javascript; charset=utf-8", "public, max-age=3600"),
        "app.css" => (include_bytes!("../static/app.css"), "text/css; charset=utf-8", "public, max-age=3600"),
        _ => return Err(AppError::not_found()),
    };
    let mut r = body.into_response();
    r.headers_mut().insert(header::CONTENT_TYPE, HeaderValue::from_str(mime).expect("ascii"));
    r.headers_mut().insert(header::CACHE_CONTROL, HeaderValue::from_str(cache).expect("ascii"));
    Ok(r)
}

// ---- export list ----------------------------------------------------------------------------

/// Header link to the Export page with the number of books in the list (`#exportnav`, replaced
/// by "Add to export list").
fn export_nav(l: Lang, base: &str, n: usize) -> Markup {
    html! {
        a #exportnav href={ (base) "/export" } {
            @if n == 0 { (l.t("web.export_list")) } @else { (l.tf("web.export_list_n", &[&n.to_string()])) }
        }
    }
}

fn with_cookie(mut resp: Response, cookie: &str) -> Response {
    if let Ok(v) = HeaderValue::from_str(cookie) {
        resp.headers_mut().append(header::SET_COOKIE, v);
    }
    resp
}

/// `POST /export/add` with `ids`: htmx gets the new header link, a plain form the Export page.
pub async fn export_add(State(state): State<AppState>, headers: HeaderMap, body: Bytes) -> AppResult<Response> {
    let ids = api::parse_ids(&body)?;
    let list = export::added(export::read(&headers), &ids);
    let cookie = export::set_cookie(&state.base, &list);
    let resp = if is_htmx(&headers) {
        html_response(export_nav(Lang::from_headers(&headers), &state.base, list.len()))
    } else {
        Redirect::to(&format!("{}/export", state.base)).into_response()
    };
    Ok(with_cookie(resp, &cookie))
}

/// `POST /export/remove` with `ids`.
pub async fn export_remove(State(state): State<AppState>, headers: HeaderMap, body: Bytes) -> AppResult<Response> {
    let ids = api::parse_ids(&body)?;
    let list: Vec<i64> = export::read(&headers).into_iter().filter(|id| !ids.contains(id)).collect();
    let resp = Redirect::to(&format!("{}/export", state.base)).into_response();
    Ok(with_cookie(resp, &export::set_cookie(&state.base, &list)))
}

/// `POST /export/clear`.
pub async fn export_clear(State(state): State<AppState>) -> Response {
    let resp = Redirect::to(&format!("{}/export", state.base)).into_response();
    with_cookie(resp, &export::set_cookie(&state.base, &[]))
}

#[derive(Deserialize, Default)]
#[serde(default)]
pub struct ExportParams {
    /// "" = the files as they are, else a converter target or "kindle".
    pub format: String,
    /// "1" = one zip.
    pub zip: Option<String>,
}

/// `POST /export/download` (format, zip): the list in one zip. Separate files are downloaded by
/// app.js from the links on the Export page; without JavaScript a zip comes anyway.
pub async fn export_download(State(state): State<AppState>, headers: HeaderMap, body: Bytes) -> AppResult<Response> {
    let p: ExportParams = serde_urlencoded::from_bytes(&body).map_err(AppError::bad_request)?;
    let books = api::export_books(&state, export::read(&headers)).await?;
    api::export_zip(&state, books, p.format.trim()).await
}

/// `/export`: the books in the list, the format and zip choice, the Export button.
pub async fn export_page(State(state): State<AppState>, headers: HeaderMap) -> AppResult<Response> {
    let ctx = page_ctx(&state, &headers).await?;
    let l = ctx.lang;
    let books = api::export_books(&state, export::read(&headers)).await?;
    let base = &ctx.base;
    let mut targets: Vec<(&str, String)> = vec![("", l.t("web.export_original").to_owned())];
    if state.converter.is_some() {
        for t in crate::convert::TARGETS {
            targets.push((t.name, t.label.to_owned()));
        }
        targets.push(("kindle", l.t("web.kindle_epub").to_owned()));
    }
    let body = html! {
        h1 { (l.t("web.export_list")) }
        @if books.is_empty() {
            p.empty { (l.t("web.export_empty")) }
        } @else {
            form #export method="post" action={ (base) "/export/download" }
                data-progress=(l.t("web.export_progress")) data-done=(l.t("web.export_done"))
                data-preparing=(l.t("web.export_preparing")) {
                fieldset {
                    legend { (l.t("web.export_format")) }
                    @for (i, (name, label)) in targets.iter().enumerate() {
                        label.choice {
                            input type="radio" name="format" value=(name) checked[i == 0];
                            " " (label)
                        }
                    }
                    @if targets.len() > 1 { p.hint { (l.t("web.export_convert_hint")) } }
                }
                label.choice title=(l.t("web.export_zip_hint")) {
                    input type="checkbox" name="zip" value="1" checked;
                    " " (l.t("web.export_zip"))
                }
                p.hint { (l.t("web.export_zip_hint")) }
                p {
                    button type="submit" { (l.t("web.export_go")) }
                    " " output {}
                }
            }
            p.count { (l.tf("web.export_books", &[&books.len().to_string()])) }
            div.tablewrap {
                table.books.export {
                    thead { tr {
                        th { (l.t("table.title")) }
                        th { (l.t("table.author")) }
                        th { (l.t("web.export_format")) }
                        th {}
                    } }
                    tbody {
                        @for b in &books {
                            @let urls: serde_json::Map<String, serde_json::Value> = targets
                                .iter()
                                .map(|(t, _)| (t.to_string(), format!("{base}{}", api::export_url(b, t)).into()))
                                .collect();
                            tr.export-book data-urls=(serde_json::Value::Object(urls).to_string()) {
                                td { a href={ (base) "/book/" (b.id) } { (b.title) } }
                                td { (b.author.as_deref().unwrap_or("")) }
                                td { (b.formats.join(", ")) }
                                td.num {
                                    form.inline method="post" action={ (base) "/export/remove" } {
                                        input type="hidden" name="ids" value=(b.id);
                                        button.link type="submit" { (l.t("web.export_remove")) }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            form.inline method="post" action={ (base) "/export/clear" } {
                button type="submit" { (l.t("web.export_clear")) }
            }
        }
    };
    let current = format!("{}/export", ctx.base);
    Ok(html_response(layout(&ctx, l.t("web.export_list"), &current, body)))
}
