//! Send to Kindle by e-mail through the desktop app: `libkeeper --send-mail ... <file>`
//! (the same SMTP client and Amazon rules as the desktop app's Send to Kindle).
//! Books go only to the addresses in the config file, never to one typed on the page.

use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::time::Duration;

use anyhow::{bail, Context, Result};
use serde::Deserialize;
use tokio::process::Command;
use tokio::sync::Semaphore;

/// `[kindle]` in the config file.
#[derive(Deserialize, Debug, Clone, Default, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct KindleConfig {
    pub smtp_host: String,
    pub smtp_port: Option<u16>,
    /// "starttls" (default), "ssl" or "none".
    pub smtp_security: Option<String>,
    pub smtp_user: Option<String>,
    /// Default: `smtp_password_file`, else the LIBKEEPER_SMTP_PASSWORD environment variable.
    pub smtp_password: Option<String>,
    pub smtp_password_file: Option<PathBuf>,
    /// Sender address; it must be on the Kindle account's approved e-mail list.
    pub from: String,
    /// Kindle addresses books can be sent to (name@kindle.com).
    #[serde(deserialize_with = "one_or_many")]
    pub to: Vec<String>,
    /// Subject "convert" for PDFs: Amazon turns them into reflowable Kindle books.
    #[serde(default)]
    pub convert_pdf: bool,
}

fn one_or_many<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Vec<String>, D::Error> {
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum OneOrMany {
        One(String),
        Many(Vec<String>),
    }
    Ok(match OneOrMany::deserialize(d)? {
        OneOrMany::One(s) => vec![s],
        OneOrMany::Many(v) => v,
    })
}

/// Amazon's limit for one e-mail.
pub const MAX_BYTES: usize = 50 * 1024 * 1024;

impl KindleConfig {
    pub fn validate(&self) -> Result<()> {
        if self.smtp_host.trim().is_empty() || self.from.trim().is_empty() {
            bail!("[kindle] needs smtp_host and from");
        }
        if self.to.is_empty() || self.to.iter().any(|t| !t.contains('@')) {
            bail!("[kindle] needs `to`: one or more Kindle e-mail addresses");
        }
        if let Some(s) = &self.smtp_security {
            if !matches!(s.to_ascii_lowercase().as_str(), "starttls" | "ssl" | "tls" | "none") {
                bail!("[kindle] smtp_security must be starttls, ssl or none");
            }
        }
        Ok(())
    }

    fn password(&self) -> Result<Option<String>> {
        if let Some(p) = &self.smtp_password {
            return Ok(Some(p.clone()));
        }
        if let Some(f) = &self.smtp_password_file {
            let text = std::fs::read_to_string(f).with_context(|| format!("reading {}", f.display()))?;
            return Ok(text.lines().next().map(str::to_owned));
        }
        Ok(None)
    }
}

pub struct Kindle {
    bin: PathBuf,
    config: KindleConfig,
    password: Option<String>,
    permits: Semaphore,
}

impl Kindle {
    pub fn new(bin: PathBuf, config: KindleConfig) -> Result<Kindle> {
        config.validate()?;
        let password = config.password()?;
        Ok(Kindle { bin, config, password, permits: Semaphore::new(1) })
    }

    pub fn addresses(&self) -> &[String] {
        &self.config.to
    }

    /// E-mail `file` to the configured address number `to`.
    pub async fn send(&self, file: &Path, to: usize) -> Result<String, String> {
        let address = self.config.to.get(to).ok_or_else(|| "unknown address".to_owned())?.clone();
        let _permit = self.permits.acquire().await.map_err(|e| e.to_string())?;
        let c = &self.config;
        let mut cmd = Command::new(&self.bin);
        cmd.arg("--send-mail")
            .args(["--host", c.smtp_host.trim()])
            .args(["--port", &c.smtp_port.unwrap_or(587).to_string()])
            .args(["--security", c.smtp_security.as_deref().unwrap_or("starttls")])
            .args(["--from", c.from.trim(), "--to", &address]);
        if let Some(u) = c.smtp_user.as_deref().filter(|u| !u.is_empty()) {
            cmd.args(["--user", u]);
        }
        if c.convert_pdf && file.extension().is_some_and(|e| e.eq_ignore_ascii_case("pdf")) {
            cmd.arg("--convert");
        }
        if let Some(p) = &self.password {
            cmd.env("LIBKEEPER_SMTP_PASSWORD", p);
        }
        cmd.arg(file).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped()).kill_on_drop(true);
        let output = tokio::time::timeout(Duration::from_secs(180), cmd.output())
            .await
            .map_err(|_| "sending took too long".to_owned())?
            .map_err(|e| format!("cannot run {}: {e}", self.bin.display()))?;
        if output.status.success() {
            tracing::info!("sent {} to {address}", file.display());
            return Ok(address);
        }
        let stderr = String::from_utf8_lossy(&output.stderr);
        let message = stderr
            .lines()
            .find_map(|l| l.strip_prefix("ERROR "))
            .map(str::to_owned)
            .unwrap_or_else(|| format!("sending failed ({})", output.status));
        tracing::warn!("send to Kindle failed: {message}");
        Err(message)
    }
}

/// A private temporary folder for one file to attach, removed when dropped.
pub struct TempFile {
    dir: PathBuf,
    pub path: PathBuf,
}

impl TempFile {
    pub fn write(name: &str, data: &[u8]) -> std::io::Result<TempFile> {
        let mut random = [0u8; 8];
        getrandom::fill(&mut random).map_err(|e| std::io::Error::other(e.to_string()))?;
        let tag: String = random.iter().map(|b| format!("{b:02x}")).collect();
        let dir = std::env::temp_dir().join(format!("libkeeper-web-{tag}"));
        std::fs::create_dir(&dir)?;
        let path = dir.join(name);
        let file = TempFile { dir, path };
        std::fs::write(&file.path, data)?;
        Ok(file)
    }
}

impl Drop for TempFile {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn config_parsing() {
        let c: KindleConfig = toml::from_str("smtp_host = \"smtp.x\"\nfrom = \"me@x\"\nto = \"k@kindle.com\"").unwrap();
        assert_eq!(c.to, ["k@kindle.com"]);
        assert!(c.validate().is_ok());
        let c: KindleConfig = toml::from_str("smtp_host = \"smtp.x\"\nfrom = \"me@x\"\nto = [\"a@kindle.com\", \"b\"]").unwrap();
        assert!(c.validate().is_err());
        let t = TempFile::write("a b.epub", b"x").unwrap();
        let dir = t.path.parent().unwrap().to_owned();
        assert_eq!(std::fs::read(&t.path).unwrap(), b"x");
        drop(t);
        assert!(!dir.exists());
    }
}
