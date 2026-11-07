//! Configuration: CLI arguments, environment variables (FB2LIB_*) and an optional TOML file.
//! Precedence: CLI/env > TOML > defaults.

use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::path::PathBuf;

use anyhow::{bail, Context, Result};
use clap::Parser;
use serde::Deserialize;

#[derive(Parser, Debug, Default)]
#[command(name = "fb2lib-web", version, about = "Read-only web interface and OPDS catalog for fb2lib")]
pub struct Cli {
    /// Path to a TOML config file.
    #[arg(long, short = 'c', env = "FB2LIB_CONFIG")]
    pub config: Option<PathBuf>,
    /// Path to the fb2lib SQLite database (opened read-only).
    #[arg(long, env = "FB2LIB_DB")]
    pub db: Option<PathBuf>,
    /// Address to listen on (default 127.0.0.1:8080).
    #[arg(long, env = "FB2LIB_BIND")]
    pub bind: Option<String>,
    /// Password protecting the whole site. Required when binding to a non-loopback address.
    #[arg(long, env = "FB2LIB_PASSWORD", hide_env_values = true)]
    pub password: Option<String>,
    /// Read the password from this file (first line) instead.
    #[arg(long, env = "FB2LIB_PASSWORD_FILE")]
    pub password_file: Option<PathBuf>,
    /// Where the library is mounted on this machine, if it differs from
    /// settings.absoluteLibraryPath (e.g. inside a container).
    #[arg(long, env = "FB2LIB_LIBRARY_ROOT")]
    pub library_root: Option<PathBuf>,
    /// Path to the desktop `fb2lib` binary; enables the "Update library" action.
    #[arg(long, env = "FB2LIB_BIN")]
    pub fb2lib_bin: Option<PathBuf>,
    /// Open the database with immutable=1 (read-only media without -wal/-shm files).
    #[arg(long, env = "FB2LIB_IMMUTABLE")]
    pub immutable: bool,
    /// Number of pooled SQLite connections.
    #[arg(long, env = "FB2LIB_POOL_SIZE")]
    pub pool_size: Option<usize>,
}

#[derive(Deserialize, Debug, Default)]
#[serde(deny_unknown_fields)]
struct FileConfig {
    db: Option<PathBuf>,
    bind: Option<String>,
    password: Option<String>,
    password_file: Option<PathBuf>,
    library_root: Option<PathBuf>,
    fb2lib_bin: Option<PathBuf>,
    immutable: Option<bool>,
    pool_size: Option<usize>,
}

#[derive(Debug, Clone)]
pub struct Config {
    pub db: PathBuf,
    pub bind: SocketAddr,
    pub password: Option<String>,
    pub library_root: Option<PathBuf>,
    pub fb2lib_bin: Option<PathBuf>,
    pub immutable: bool,
    pub pool_size: usize,
}

impl Config {
    pub fn from_cli(cli: Cli) -> Result<Config> {
        let file: FileConfig = match &cli.config {
            Some(path) => {
                let text = std::fs::read_to_string(path)
                    .with_context(|| format!("reading config {}", path.display()))?;
                toml::from_str(&text).with_context(|| format!("parsing config {}", path.display()))?
            }
            None => FileConfig::default(),
        };
        let db = cli
            .db
            .or(file.db)
            .context("no database given (use --db, FB2LIB_DB or `db = ...` in the config file)")?;
        let bind = parse_bind(cli.bind.or(file.bind).as_deref().unwrap_or("127.0.0.1:8080"))?;
        let mut password = cli.password.or(file.password);
        if password.is_none() {
            if let Some(pf) = cli.password_file.or(file.password_file) {
                let text = std::fs::read_to_string(&pf)
                    .with_context(|| format!("reading password file {}", pf.display()))?;
                password = text.lines().next().map(str::to_owned);
            }
        }
        let password = password.filter(|p| !p.is_empty());
        let config = Config {
            db,
            bind,
            password,
            library_root: cli.library_root.or(file.library_root),
            fb2lib_bin: cli.fb2lib_bin.or(file.fb2lib_bin),
            immutable: cli.immutable || file.immutable.unwrap_or(false),
            pool_size: cli.pool_size.or(file.pool_size).unwrap_or(8).clamp(1, 64),
        };
        config.validate()?;
        Ok(config)
    }

    pub fn validate(&self) -> Result<()> {
        if !self.bind.ip().is_loopback() && self.password.is_none() {
            bail!(
                "refusing to listen on non-loopback address {} without a password; \
                 set --password / FB2LIB_PASSWORD / password_file",
                self.bind
            );
        }
        Ok(())
    }
}

pub fn parse_bind(s: &str) -> Result<SocketAddr> {
    if let Ok(addr) = s.parse::<SocketAddr>() {
        return Ok(addr);
    }
    if let Some(port) = s.strip_prefix("localhost:") {
        let port: u16 = port.parse().with_context(|| format!("invalid port in {s}"))?;
        return Ok(SocketAddr::new(IpAddr::V4(Ipv4Addr::LOCALHOST), port));
    }
    bail!("invalid bind address {s:?} (expected IP:PORT)")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn non_loopback_requires_password() {
        let cli = Cli { db: Some("x.sqlite".into()), bind: Some("0.0.0.0:8080".into()), ..Default::default() };
        assert!(Config::from_cli(cli).is_err());
        let cli = Cli {
            db: Some("x.sqlite".into()),
            bind: Some("0.0.0.0:8080".into()),
            password: Some("s3cret".into()),
            ..Default::default()
        };
        assert!(Config::from_cli(cli).is_ok());
        let cli = Cli { db: Some("x.sqlite".into()), ..Default::default() };
        let c = Config::from_cli(cli).unwrap();
        assert_eq!(c.bind.to_string(), "127.0.0.1:8080");
    }
}
