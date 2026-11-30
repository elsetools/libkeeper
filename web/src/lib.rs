//! libkeeper-web: read-only web interface + OPDS catalog over an libkeeper SQLite database.

pub mod api;
pub mod auth;
pub mod config;
pub mod convert;
pub mod cover;
pub mod db;
pub mod error;
pub mod export;
pub mod facets;
pub mod formats;
pub mod fulltext;
pub mod genres;
pub mod i18n;
pub mod insights;
pub mod kindle;
pub mod languages;
pub mod library;
pub mod opds;
pub mod query;
pub mod search_key;
pub mod ui;
pub mod update;

use std::sync::Arc;

use axum::routing::{get, post};
use axum::Router;

pub use config::Config;

/// One collection served by this server: its database, library folder and per-database caches.
pub struct Collection {
    /// Short name in URLs: `/c/<id>/...`.
    pub id: String,
    pub name: String,
    /// Prefix of this collection's links: "" when the server has one collection, else `/c/<id>`.
    pub base: String,
    pub pool: Arc<db::Pool>,
    /// The server config with `db` / `library_root` / `immutable` of this collection.
    pub config: Arc<Config>,
    pub update: Arc<update::UpdateManager>,
    pub facets: Arc<facets::FacetCache>,
    /// `<db>.fulltext.sqlite` written by the desktop app (Tools → Full-text index), if present.
    pub fulltext: Option<Arc<fulltext::FullText>>,
}

#[derive(Clone)]
pub struct AppState {
    // The collection this request is for (fields copied from `collections[current]`).
    pub pool: Arc<db::Pool>,
    pub config: Arc<Config>,
    pub update: Arc<update::UpdateManager>,
    pub facets: Arc<facets::FacetCache>,
    pub fulltext: Option<Arc<fulltext::FullText>>,
    pub base: Arc<str>,
    pub current: usize,
    /// Served at `/` and `/opds` without a `/c/<id>` prefix (only when there are several
    /// collections: the root pages then link to the collections).
    pub root_alias: bool,
    // Shared by all collections.
    pub auth: Arc<auth::Auth>,
    pub collections: Arc<Vec<Arc<Collection>>>,
    pub insights: Arc<insights::Insights>,
    /// "Download as EPUB/KEPUB/AZW3/MOBI" (the desktop app's converter), when configured.
    pub converter: Option<Arc<convert::Converter>>,
    /// Send to Kindle, when configured.
    pub kindle: Option<Arc<kindle::Kindle>>,
}

impl AppState {
    /// Open every collection's database (read-only, schema checked) and build the state of the
    /// first (default) collection.
    pub fn new(config: Config) -> anyhow::Result<AppState> {
        config.validate()?;
        let list = config.collection_list();
        let several = list.len() > 1;
        let mut collections: Vec<Arc<Collection>> = Vec::new();
        for (i, c) in list.iter().enumerate() {
            let immutable = c.immutable.unwrap_or(config.immutable);
            let pool = db::Pool::open(&c.db, immutable, config.pool_size)
                .map_err(|e| anyhow::anyhow!("collection {}: {e:#}", c.db.display()))?;
            let stored_name = pool.with_conn(|conn| Ok(db::setting(conn, "collectionName")?))?;
            let file_stem = c.db.file_stem().map(|s| s.to_string_lossy().into_owned()).unwrap_or_default();
            let name = c
                .name
                .clone()
                .or(stored_name.filter(|n| !n.trim().is_empty()))
                .unwrap_or_else(|| if file_stem.is_empty() { format!("{}", i + 1) } else { file_stem.clone() });
            let mut id = c.id.clone().map(|s| slug(&s)).filter(|s| !s.is_empty()).unwrap_or_else(|| {
                [slug(&name), slug(&file_stem)].into_iter().find(|s| !s.is_empty()).unwrap_or_else(|| format!("{}", i + 1))
            });
            if collections.iter().any(|x| x.id == id) {
                id = format!("{id}-{}", i + 1);
            }
            let mut cfg = config.clone();
            cfg.db = c.db.clone();
            cfg.library_root = c.library_root.clone();
            cfg.immutable = immutable;
            collections.push(Arc::new(Collection {
                base: if several { format!("/c/{id}") } else { String::new() },
                id,
                name,
                pool,
                update: Arc::new(update::UpdateManager::new(config.libkeeper_bin.clone(), c.db.clone())),
                facets: Arc::new(facets::FacetCache::default()),
                fulltext: fulltext::FullText::open_for(&c.db, immutable).map(Arc::new),
                config: Arc::new(cfg),
            }));
        }
        let collections = Arc::new(collections);
        let state = AppState {
            pool: collections[0].pool.clone(),
            config: collections[0].config.clone(),
            update: collections[0].update.clone(),
            facets: collections[0].facets.clone(),
            fulltext: collections[0].fulltext.clone(),
            base: collections[0].base.as_str().into(),
            current: 0,
            root_alias: false,
            auth: Arc::new(auth::Auth::new(config.password.clone()).with_trusted_proxies(config.trusted_proxies.clone())),
            converter: config.converter.clone().map(|b| Arc::new(convert::Converter::new(b))),
            kindle: match (&config.converter, &config.kindle) {
                (Some(bin), Some(k)) => Some(Arc::new(kindle::Kindle::new(bin.clone(), k.clone())?)),
                _ => None,
            },
            insights: Arc::new(insights::Insights::new(collections.iter().map(|c| (c.pool.clone(), c.config.db.clone())).collect())),
            collections,
        };
        Ok(state)
    }

    /// The state for collection `i`.
    pub fn for_collection(&self, i: usize) -> AppState {
        let c = &self.collections[i];
        AppState {
            pool: c.pool.clone(),
            config: c.config.clone(),
            update: c.update.clone(),
            facets: c.facets.clone(),
            fulltext: c.fulltext.clone(),
            base: c.base.as_str().into(),
            current: i,
            root_alias: false,
            ..self.clone()
        }
    }

    pub fn collection(&self) -> &Collection {
        &self.collections[self.current]
    }

    /// Updating requires the desktop binary and a password (the action must be authenticated).
    pub fn update_enabled(&self) -> bool {
        self.update.configured() && self.auth.enabled()
    }
}

/// URL-safe id: lower-case ASCII letters, digits and '-' (other characters dropped).
fn slug(s: &str) -> String {
    let mut out = String::new();
    for ch in s.trim().chars() {
        if ch.is_ascii_alphanumeric() {
            out.push(ch.to_ascii_lowercase());
        } else if !out.is_empty() && !out.ends_with('-') && (ch.is_whitespace() || "-_.".contains(ch)) {
            out.push('-');
        }
    }
    out.trim_end_matches('-').to_owned()
}

/// Routes of one collection (served at `/` with one collection, at `/c/<id>` with several).
fn collection_routes() -> Router<AppState> {
    Router::new()
        .route("/health", get(api::health))
        // JSON API
        .route("/api/books", get(api::books))
        .route("/api/books/{id}", get(api::book))
        .route("/api/books/{id}/download", get(api::download))
        .route("/api/books/{id}/convert/{target}", get(api::convert))
        .route("/api/books/{id}/kindle", post(api::send_to_kindle))
        .route("/api/books/{id}/cover", get(api::cover))
        .route("/books/{id}/cover", get(api::cover))
        .route("/api/groups", get(api::groups))
        .route("/api/download", post(api::download_many))
        .route("/api/genres", get(api::genres))
        .route("/api/languages", get(api::languages))
        .route("/api/authors", get(api::authors))
        .route("/api/series", get(api::series))
        .route("/api/update", get(api::update_status).post(api::update_start))
        // OPDS
        .route("/opds", get(opds::root))
        .route("/opds/opensearch.xml", get(opds::opensearch))
        .route("/opds/search", get(opds::search))
        .route("/opds/new", get(opds::new_arrivals))
        .route("/opds/authors", get(opds::authors))
        .route("/opds/author/{id}", get(opds::author_books))
        .route("/opds/genres", get(opds::genres))
        .route("/opds/genre/{code}", get(opds::genre_books))
        .route("/opds/series", get(opds::series))
        .route("/opds/series/books", get(opds::series_books))
        .route("/opds/groups", get(opds::groups))
        .route("/opds/group/{id}", get(opds::group_books))
        // HTML
        .route("/", get(ui::index))
        .route("/rows", get(ui::rows))
        .route("/count", get(ui::count))
        .route("/book/{id}", get(ui::book_page))
        .route("/book/{id}/kindle", post(ui::kindle_post))
        .route("/groups", get(ui::groups_page))
        .route("/export", get(ui::export_page))
        .route("/export/add", post(ui::export_add))
        .route("/export/remove", post(ui::export_remove))
        .route("/export/clear", post(ui::export_clear))
        .route("/export/download", post(ui::export_download))
        .route("/update", get(ui::update_page).post(ui::update_post))
        .route("/update/status", get(ui::update_fragment))
}

pub fn router(state: AppState) -> Router {
    // Pages that do not belong to a collection.
    let global = Router::new()
        .route("/login", get(ui::login_form).post(ui::login))
        .route("/logout", post(ui::logout))
        .route("/lang/{code}", get(ui::set_lang))
        .route("/static/{file}", get(ui::static_file))
        .with_state(state.clone());
    let mut app = Router::new().merge(global);
    if state.collections.len() == 1 {
        app = app.merge(collection_routes().with_state(state.for_collection(0)));
    } else {
        // The first collection also answers at the old unprefixed URLs (bookmarks, OPDS readers set
        // up before more collections were added); `/` and `/opds` there show the collection list.
        let mut root = state.for_collection(0);
        root.root_alias = true;
        app = app.merge(collection_routes().with_state(root));
        for i in 0..state.collections.len() {
            let c = &state.collections[i];
            app = app.nest(&c.base, collection_routes().with_state(state.for_collection(i)));
        }
    }
    app.layer(axum::middleware::from_fn_with_state(state.clone(), auth::require_auth))
        .layer(axum::middleware::from_fn(auth::security))
}
