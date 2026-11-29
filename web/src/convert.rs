//! Converting a book for download or Send to Kindle with the desktop app's built-in converter:
//! `libkeeper --convert - - --from fb2|epub --to epub|kepub|azw3|mobi [metadata...]`
//! (book on stdin, result on stdout). The library metadata is passed along, as the desktop app
//! does when it exports or sends a book.

use std::path::PathBuf;
use std::process::Stdio;
use std::time::Duration;

use tokio::io::AsyncWriteExt;
use tokio::process::Command;
use tokio::sync::Semaphore;

/// One output format of the converter.
#[derive(Debug, PartialEq, Eq)]
pub struct Target {
    /// Name in URLs and for `--to`.
    pub name: &'static str,
    /// File name extension, without the leading dot.
    pub ext: &'static str,
    pub mime: &'static str,
    /// Button label (format names are not translated).
    pub label: &'static str,
}

pub const TARGETS: &[Target] = &[
    Target { name: "epub", ext: "epub", mime: crate::api::EPUB_MIME, label: "EPUB" },
    Target { name: "kepub", ext: "kepub.epub", mime: "application/kepub+zip", label: "KEPUB (Kobo)" },
    Target { name: "azw3", ext: "azw3", mime: "application/vnd.amazon.ebook", label: "AZW3 (Kindle)" },
    Target { name: "mobi", ext: "mobi", mime: "application/x-mobipocket-ebook", label: "MOBI (Kindle, old)" },
];

pub fn target(name: &str) -> Option<&'static Target> {
    TARGETS.iter().find(|t| t.name == name)
}

/// The file a book is converted from (BookFiles::exportSource): EPUB first, then FB2.
pub fn source_format(formats: &[String]) -> Option<&'static str> {
    ["epub", "fb2"].into_iter().find(|s| formats.iter().any(|f| f == s))
}

/// Formats a book with these files can be converted to: it needs an EPUB or FB2 file, and a
/// format it already has is downloaded as it is instead.
pub fn offered(formats: &[String]) -> Vec<&'static Target> {
    if source_format(formats).is_none() {
        return Vec::new();
    }
    TARGETS.iter().filter(|t| !formats.iter().any(|f| f == t.name)).collect()
}

/// Library metadata written into the converted book.
#[derive(Debug, Default, Clone)]
pub struct Meta {
    pub title: String,
    pub authors: Vec<String>,
    pub series: Option<String>,
    pub series_number: Option<i64>,
    pub language: Option<String>,
    pub year: Option<i64>,
    pub genres: Vec<String>,
    pub annotation: Option<String>,
}

impl Meta {
    fn args(&self) -> Vec<String> {
        let mut a = Vec::new();
        let mut push = |k: &str, v: &str| {
            let v = v.trim();
            if !v.is_empty() {
                a.push(k.to_owned());
                a.push(v.to_owned());
            }
        };
        push("--title", &self.title);
        for author in &self.authors {
            push("--author", author);
        }
        push("--series", self.series.as_deref().unwrap_or(""));
        push("--series-number", &self.series_number.filter(|n| *n > 0).map(|n| n.to_string()).unwrap_or_default());
        push("--language", self.language.as_deref().unwrap_or(""));
        push("--year", &self.year.filter(|y| *y > 0).map(|y| y.to_string()).unwrap_or_default());
        for genre in &self.genres {
            push("--genre", genre);
        }
        push("--annotation", self.annotation.as_deref().unwrap_or(""));
        a
    }
}

#[derive(Debug)]
pub enum ConvertError {
    /// The converter rejected the book (message from its `ERROR` line).
    Failed(String),
    /// The converter could not be run or took too long.
    Unavailable(String),
}

impl std::fmt::Display for ConvertError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ConvertError::Failed(m) | ConvertError::Unavailable(m) => f.write_str(m),
        }
    }
}

/// Runs the converter, a few books at a time (each holds a book and its result in memory).
pub struct Converter {
    bin: PathBuf,
    permits: Semaphore,
    timeout: Duration,
}

/// Books larger than this are not converted (FB2 with many images is rarely over 30 MB).
pub const MAX_INPUT: usize = 64 * 1024 * 1024;

impl Converter {
    pub fn new(bin: PathBuf) -> Converter {
        Converter { bin, permits: Semaphore::new(2), timeout: Duration::from_secs(180) }
    }

    pub async fn convert(&self, data: Vec<u8>, from: &str, to: &str, meta: &Meta) -> Result<Vec<u8>, ConvertError> {
        self.run(data, from, to, meta, &[]).await
    }

    /// An EPUB for Send to Kindle: soft hyphens (Kindle breaks Russian, Belarusian, Ukrainian
    /// and Polish words only there), an approximate page list, a "Contents" page; shop pages and
    /// watermarks removed.
    pub async fn convert_for_kindle(&self, data: Vec<u8>, from: &str, meta: &Meta) -> Result<Vec<u8>, ConvertError> {
        self.run(data, from, "epub", meta, &["--for-kindle"]).await
    }

    async fn run(&self, data: Vec<u8>, from: &str, to: &str, meta: &Meta, extra: &[&str]) -> Result<Vec<u8>, ConvertError> {
        if data.len() > MAX_INPUT {
            return Err(ConvertError::Failed(format!("book too large to convert ({} MB)", data.len() / (1024 * 1024))));
        }
        let _permit = self.permits.acquire().await.map_err(|e| ConvertError::Unavailable(e.to_string()))?;
        let mut child = Command::new(&self.bin)
            .args(["--convert", "-", "-", "--from", from, "--to", to])
            .args(meta.args())
            .args(extra)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .kill_on_drop(true)
            .spawn()
            .map_err(|e| ConvertError::Unavailable(format!("cannot run {}: {e}", self.bin.display())))?;
        let mut stdin = child.stdin.take().expect("piped stdin");
        // Written concurrently with reading the output, so a big book cannot deadlock the pipes.
        let writer = tokio::spawn(async move {
            let _ = stdin.write_all(&data).await;
            let _ = stdin.shutdown().await;
        });
        let output = tokio::time::timeout(self.timeout, child.wait_with_output())
            .await
            .map_err(|_| ConvertError::Unavailable("conversion took too long".into()))?
            .map_err(|e| ConvertError::Unavailable(format!("converter failed: {e}")))?;
        let _ = writer.await;
        if output.status.success() && !output.stdout.is_empty() {
            return Ok(output.stdout);
        }
        let stderr = String::from_utf8_lossy(&output.stderr);
        let message = stderr
            .lines()
            .find_map(|l| l.strip_prefix("ERROR "))
            .map(str::to_owned)
            .unwrap_or_else(|| format!("converter exited with {}", output.status));
        tracing::warn!("conversion {from} → {to} failed: {message}");
        Err(ConvertError::Failed(message))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(s: &[&str]) -> Vec<String> {
        s.iter().map(|x| x.to_string()).collect()
    }

    #[test]
    fn offered_targets() {
        let names = |f: &[&str]| offered(&v(f)).iter().map(|t| t.name).collect::<Vec<_>>();
        assert_eq!(names(&["fb2"]), ["epub", "kepub", "azw3", "mobi"]);
        assert_eq!(names(&["epub", "pdf"]), ["kepub", "azw3", "mobi"]);
        assert_eq!(names(&["fb2", "azw3"]), ["epub", "kepub", "mobi"]);
        assert!(names(&["pdf", "djvu"]).is_empty());
        assert_eq!(source_format(&v(&["fb2", "epub"])), Some("epub"));
        assert_eq!(source_format(&v(&["pdf", "fb2"])), Some("fb2"));
    }

    #[test]
    fn metadata_arguments() {
        let m = Meta {
            title: "T".into(),
            authors: v(&["A B", " "]),
            series_number: Some(0),
            year: Some(1999),
            ..Default::default()
        };
        assert_eq!(m.args(), v(&["--title", "T", "--author", "A B", "--year", "1999"]));
    }
}
