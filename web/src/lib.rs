//! libkeeper-web: read-only web interface + OPDS catalog over an libkeeper SQLite database.

pub mod api;
pub mod auth;
pub mod config;
pub mod cover;
pub mod db;
pub mod error;
pub mod facets;
pub mod formats;
pub mod genres;
pub mod i18n;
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

#[derive(Clone)]
pub struct AppState {
    pub pool: Arc<db::Pool>,
    pub config: Arc<Config>,
    pub auth: Arc<auth::Auth>,
    pub update: Arc<update::UpdateManager>,
    pub facets: Arc<facets::FacetCache>,
}

impl AppState {
    /// Open the database (read-only, schema checked) and build the state.
    pub fn new(config: Config) -> anyhow::Result<AppState> {
        config.validate()?;
        let pool = db::Pool::open(&config.db, config.immutable, config.pool_size)?;
        Ok(AppState {
            pool,
            auth: Arc::new(auth::Auth::new(config.password.clone())),
            update: Arc::new(update::UpdateManager::new(config.libkeeper_bin.clone(), config.db.clone())),
            facets: Arc::new(facets::FacetCache::default()),
            config: Arc::new(config),
        })
    }

    /// Updating requires the desktop binary and a password (the action must be authenticated).
    pub fn update_enabled(&self) -> bool {
        self.update.configured() && self.auth.enabled()
    }
}

pub fn router(state: AppState) -> Router {
    Router::new()
        .route("/health", get(api::health))
        // JSON API
        .route("/api/books", get(api::books))
        .route("/api/books/{id}", get(api::book))
        .route("/api/books/{id}/download", get(api::download))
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
        .route("/groups", get(ui::groups_page))
        .route("/login", get(ui::login_form).post(ui::login))
        .route("/logout", post(ui::logout))
        .route("/lang/{code}", get(ui::set_lang))
        .route("/update", get(ui::update_page).post(ui::update_post))
        .route("/update/status", get(ui::update_fragment))
        .route("/static/{file}", get(ui::static_file))
        .layer(axum::middleware::from_fn_with_state(state.clone(), auth::require_auth))
        .layer(axum::middleware::from_fn(auth::security))
        .with_state(state)
}
