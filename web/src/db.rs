//! Small read-only SQLite connection pool. Queries run on the blocking thread pool.

use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::{bail, Context, Result};
use rusqlite::{Connection, OpenFlags, OptionalExtension};
use tokio::sync::Semaphore;

/// The only schema version this server understands (docs/schema.md).
pub const SUPPORTED_SCHEMA_VERSION: &str = "5";

/// Ids of the rows that are another format of a book (`format_of IS NOT NULL`, never shown as
/// books, docs/schema.md "Multi-format books"), from the partial index `idx_books_format_of`.
/// Used as `id NOT IN ...` in small per-prefix queries and as `id IN ...` to subtract hidden
/// rows from counts; big page queries use `query::Hidden` instead (a per-row NOT IN probe
/// costs ~+50% on a full sort of 471k rows).
pub const NOT_FORMAT_OF: &str = "(SELECT id FROM books WHERE format_of IS NOT NULL)";

pub struct Pool {
    uri: String,
    conns: Mutex<Vec<Connection>>,
    permits: Semaphore,
}

fn db_uri(path: &Path, immutable: bool) -> Result<String> {
    let abs = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir()?.join(path)
    };
    let s = abs.to_str().context("database path is not valid UTF-8")?;
    let encoded: String = percent_encoding::utf8_percent_encode(s, URI_PATH).to_string();
    let mut uri = format!("file:{encoded}?mode=ro");
    if immutable {
        uri.push_str("&immutable=1");
    }
    Ok(uri)
}

const URI_PATH: &percent_encoding::AsciiSet = &percent_encoding::CONTROLS
    .add(b' ')
    .add(b'?')
    .add(b'#')
    .add(b'%')
    .add(b'"')
    .add(b'<')
    .add(b'>');

impl Pool {
    /// Open the pool and verify the schema version. Fails if the database does not exist
    /// (read-only mode never creates files) or has an unknown schema version.
    pub fn open(path: &Path, immutable: bool, size: usize) -> Result<Arc<Pool>> {
        let pool = Self::open_unchecked(path, immutable, size)?;
        pool.with_conn(check_schema)?;
        Ok(pool)
    }

    /// Open a read-only pool without the library schema check (the full-text index file).
    pub fn open_unchecked(path: &Path, immutable: bool, size: usize) -> Result<Arc<Pool>> {
        if !path.is_file() {
            bail!("database {} does not exist", path.display());
        }
        let pool = Pool {
            uri: db_uri(path, immutable)?,
            conns: Mutex::new(Vec::new()),
            permits: Semaphore::new(size),
        };
        let conn = pool.connect()?;
        pool.conns.lock().unwrap().push(conn);
        Ok(Arc::new(pool))
    }

    fn connect(&self) -> Result<Connection> {
        let flags = OpenFlags::SQLITE_OPEN_READ_ONLY
            | OpenFlags::SQLITE_OPEN_URI
            | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = Connection::open_with_flags(&self.uri, flags)
            .with_context(|| format!("opening {}", self.uri))?;
        conn.busy_timeout(Duration::from_secs(5))?;
        conn.pragma_update(None, "query_only", 1)?;
        register_functions(&conn)?;
        Ok(conn)
    }

    /// Run `f` with a pooled connection on the current thread (startup, background jobs).
    pub fn with_conn<F, R>(&self, f: F) -> Result<R>
    where
        F: FnOnce(&Connection) -> Result<R>,
    {
        let conn = match self.conns.lock().unwrap().pop() {
            Some(c) => c,
            None => self.connect()?,
        };
        let result = f(&conn);
        self.conns.lock().unwrap().push(conn);
        result
    }

    /// Run `f` with a pooled connection on the blocking thread pool.
    pub async fn run<F, R>(self: &Arc<Self>, f: F) -> Result<R>
    where
        F: FnOnce(&Connection) -> Result<R> + Send + 'static,
        R: Send + 'static,
    {
        let _permit = self.permits.acquire().await.context("pool closed")?;
        let this = Arc::clone(self);
        tokio::task::spawn_blocking(move || {
            let conn = match this.conns.lock().unwrap().pop() {
                Some(c) => c,
                None => this.connect()?,
            };
            let result = f(&conn);
            this.conns.lock().unwrap().push(conn);
            result
        })
        .await
        .context("database task panicked")?
    }
}

/// `fold(text)` = searchKey(text), the same SQL function the desktop app registers: the
/// annotation / keywords filters compare `fold(column) LIKE '%' || searchKey(needle) || '%'`.
fn register_functions(conn: &Connection) -> Result<()> {
    use rusqlite::functions::FunctionFlags;
    conn.create_scalar_function(
        "fold",
        1,
        FunctionFlags::SQLITE_UTF8 | FunctionFlags::SQLITE_DETERMINISTIC | FunctionFlags::SQLITE_INNOCUOUS,
        |ctx| {
            Ok(match ctx.get_raw(0) {
                rusqlite::types::ValueRef::Text(t) => Some(crate::search_key::search_key(&String::from_utf8_lossy(t))),
                _ => None,
            })
        },
    )?;
    Ok(())
}

/// Whether `table` has `column` (columns added by newer desktop versions, e.g. user_books.opened_at).
pub fn has_column(conn: &Connection, table: &str, column: &str) -> Result<bool> {
    let mut stmt = conn.prepare(&format!("SELECT 1 FROM pragma_table_info('{table}') WHERE name = ?1"))?;
    Ok(stmt.exists([column])?)
}

pub fn setting(conn: &Connection, key: &str) -> Result<Option<String>> {
    Ok(conn
        .query_row("SELECT value FROM settings WHERE key = ?1", [key], |r| r.get::<_, Option<String>>(0))
        .optional()?
        .flatten())
}

pub fn check_schema(conn: &Connection) -> Result<()> {
    let has_settings: bool = conn.query_row(
        "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='settings'",
        [],
        |r| r.get::<_, i64>(0).map(|n| n > 0),
    )?;
    if !has_settings {
        bail!("not an libkeeper database: no settings table");
    }
    match setting(conn, "schemaVersion")? {
        Some(v) if v.trim() == SUPPORTED_SCHEMA_VERSION => Ok(()),
        Some(v) if matches!(v.trim(), "3" | "4") => bail!(
            "this database uses libkeeper schemaVersion {}; this server needs {SUPPORTED_SCHEMA_VERSION}. \
             Open the database once in the libkeeper desktop app (it upgrades the schema in place), \
             then start libkeeper-web again.",
            v.trim()
        ),
        Some(v) => bail!(
            "unsupported libkeeper schemaVersion {v:?}; this server understands only {SUPPORTED_SCHEMA_VERSION}. \
             Open the database with a matching desktop app version or upgrade libkeeper-web."
        ),
        None => bail!("settings.schemaVersion is missing; expected {SUPPORTED_SCHEMA_VERSION}"),
    }
}

/// Settings the web server needs per request.
#[derive(Debug, Clone, Default)]
pub struct LibrarySettings {
    pub absolute_library_path: Option<PathBuf>,
    pub collection_name: Option<String>,
    pub last_scan: Option<String>,
    pub fts_valid: bool,
}

pub fn library_settings(conn: &Connection) -> Result<LibrarySettings> {
    let mut s = LibrarySettings::default();
    let mut stmt = conn.prepare(
        "SELECT key, value FROM settings WHERE key IN \
         ('absoluteLibraryPath','collectionName','lastScan','ftsValid')",
    )?;
    let rows = stmt.query_map([], |r| Ok((r.get::<_, String>(0)?, r.get::<_, Option<String>>(1)?)))?;
    for row in rows {
        let (k, v) = row?;
        let Some(v) = v else { continue };
        match k.as_str() {
            "absoluteLibraryPath" if !v.is_empty() => s.absolute_library_path = Some(PathBuf::from(v)),
            "collectionName" if !v.is_empty() => s.collection_name = Some(v),
            "lastScan" if !v.is_empty() => s.last_scan = Some(v),
            "ftsValid" => s.fts_valid = v.trim() == "1",
            _ => {}
        }
    }
    Ok(s)
}

pub fn fts_valid(conn: &Connection) -> Result<bool> {
    Ok(setting(conn, "ftsValid")?.is_some_and(|v| v.trim() == "1"))
}
