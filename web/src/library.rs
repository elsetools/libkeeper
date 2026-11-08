//! Reading a book from disk (docs/schema.md "Reading a book") with the path-safety rule.

use std::fs::File;
use std::io::{Read, Write};
use std::path::{Component, Path, PathBuf};

use std::fmt;

/// Upper bound for one decompressed member (protects against zip bombs).
pub const MAX_MEMBER_SIZE: u64 = 256 * 1024 * 1024;
/// Separator of nested zip members in `entry_path`.
pub const ENTRY_SEPARATOR: char = '\u{1f}';

#[derive(Debug)]
pub enum BookError {
    /// archive_path is outside the library root (or the root is not configured).
    Forbidden(String),
    /// File or zip member missing.
    NotFound(String),
    /// I/O or corrupt archive.
    Io(String),
}

impl fmt::Display for BookError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            BookError::Forbidden(m) => write!(f, "forbidden: {m}"),
            BookError::NotFound(m) => write!(f, "not found: {m}"),
            BookError::Io(m) => write!(f, "read error: {m}"),
        }
    }
}

impl std::error::Error for BookError {}

fn has_parent_component(p: &Path) -> bool {
    p.components().any(|c| matches!(c, Component::ParentDir))
}

/// Map `archive_path` to a real file and enforce that it lies inside the library root.
///
/// * `archive_path` — relative to the library root (schema v4). An absolute path is accepted
///   only when it lies inside `absolute_library_path` (it is then made relative).
/// * `absolute_library_path` — `settings.absoluteLibraryPath`.
/// * `mount_override` — where that folder is mounted on this machine (optional).
pub fn resolve_archive(
    archive_path: &str,
    absolute_library_path: Option<&Path>,
    mount_override: Option<&Path>,
) -> Result<PathBuf, BookError> {
    let lib = absolute_library_path
        .ok_or_else(|| BookError::Forbidden("settings.absoluteLibraryPath is not set".into()))?;
    let archive = Path::new(archive_path);
    if archive_path.is_empty() || has_parent_component(archive) {
        return Err(BookError::Forbidden(format!("suspicious archive path {archive_path:?}")));
    }
    let rel: &Path = if archive.is_absolute() {
        archive
            .strip_prefix(lib)
            .map_err(|_| BookError::Forbidden(format!("{archive_path:?} is outside the library")))?
    } else {
        archive
    };
    // Only plain names below the root (no root/prefix components after stripping).
    if !rel.components().all(|c| matches!(c, Component::Normal(_) | Component::CurDir)) {
        return Err(BookError::Forbidden(format!("suspicious archive path {archive_path:?}")));
    }
    let root = mount_override.unwrap_or(lib).to_path_buf();
    let candidate = root.join(rel);
    let root = root
        .canonicalize()
        .map_err(|e| BookError::NotFound(format!("library root {}: {e}", root.display())))?;
    let candidate = candidate
        .canonicalize()
        .map_err(|e| BookError::NotFound(format!("{}: {e}", candidate.display())))?;
    if !candidate.starts_with(&root) || candidate == root {
        return Err(BookError::Forbidden(format!("{archive_path:?} is outside the library")));
    }
    Ok(candidate)
}

pub(crate) fn read_limited(mut r: impl Read, what: &str) -> Result<Vec<u8>, BookError> {
    let mut buf = Vec::new();
    (&mut r)
        .take(MAX_MEMBER_SIZE + 1)
        .read_to_end(&mut buf)
        .map_err(|e| BookError::Io(format!("{what}: {e}")))?;
    if buf.len() as u64 > MAX_MEMBER_SIZE {
        return Err(BookError::Io(format!("{what}: larger than {MAX_MEMBER_SIZE} bytes")));
    }
    Ok(buf)
}

pub(crate) fn read_member<R: Read + std::io::Seek>(archive: R, name: &str, what: &str) -> Result<Vec<u8>, BookError> {
    let mut zip = zip::ZipArchive::new(archive).map_err(|e| BookError::Io(format!("{what}: {e}")))?;
    let member = match zip.by_name(name) {
        Ok(m) => m,
        Err(zip::result::ZipError::FileNotFound) => {
            return Err(BookError::NotFound(format!("{what}: member {name:?} not found")))
        }
        Err(e) => return Err(BookError::Io(format!("{what}: {e}"))),
    };
    read_limited(member, &format!("{what}::{name}"))
}

/// Read the book file (`.fb2` or `.epub`) of a book stored at `path` (already resolved) / `entry_path`.
pub fn read_book(path: &Path, entry_path: &str) -> Result<Vec<u8>, BookError> {
    let what = path.display().to_string();
    let file = File::open(path).map_err(|e| match e.kind() {
        std::io::ErrorKind::NotFound => BookError::NotFound(what.clone()),
        _ => BookError::Io(format!("{what}: {e}")),
    })?;
    if entry_path.is_empty() {
        return read_limited(file, &what);
    }
    let mut segments = entry_path.split(ENTRY_SEPARATOR);
    let first = segments.next().unwrap_or_default();
    let mut bytes = read_member(std::io::BufReader::new(file), first, &what)?;
    let mut chain = format!("{what}::{first}");
    for seg in segments {
        bytes = read_member(std::io::Cursor::new(bytes), seg, &chain)?;
        chain = format!("{chain}::{seg}");
    }
    Ok(bytes)
}

/// Make a file-system-safe file name (without extension) from author and title.
pub fn download_basename(author: Option<&str>, title: &str, id: i64) -> String {
    let raw = match author.map(str::trim).filter(|a| !a.is_empty()) {
        Some(a) => format!("{a} - {title}"),
        None => title.to_owned(),
    };
    let mut out: String = raw
        .chars()
        .map(|c| if c.is_control() || r#"/\:*?"<>|"#.contains(c) { '_' } else { c })
        .collect();
    out = out.trim().trim_matches('.').to_owned();
    if out.chars().count() > 120 {
        out = out.chars().take(120).collect::<String>().trim_end().to_owned();
    }
    if out.is_empty() {
        format!("book-{id}")
    } else {
        out
    }
}

/// One file to put in a zip.
pub struct ZipItem {
    pub name: String,
    pub data: Vec<u8>,
}

/// Build a zip archive in memory (names are de-duplicated).
pub fn build_zip(items: &[ZipItem]) -> Result<Vec<u8>, BookError> {
    let io = |e: zip::result::ZipError| BookError::Io(e.to_string());
    let mut zw = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
    let opts = zip::write::SimpleFileOptions::default()
        .compression_method(zip::CompressionMethod::Deflated)
        .large_file(false);
    let mut used = std::collections::HashSet::new();
    for item in items {
        let mut name = item.name.clone();
        let mut n = 1;
        while !used.insert(name.clone()) {
            n += 1;
            name = match item.name.rsplit_once('.') {
                Some((stem, ext)) => format!("{stem} ({n}).{ext}"),
                None => format!("{} ({n})", item.name),
            };
        }
        zw.start_file(name, opts).map_err(io)?;
        zw.write_all(&item.data).map_err(|e| BookError::Io(e.to_string()))?;
    }
    Ok(zw.finish().map_err(io)?.into_inner())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn basename_sanitizes() {
        assert_eq!(download_basename(Some("A/B"), "x:y?", 1), "A_B - x_y_");
        assert_eq!(download_basename(None, "...", 7), "book-7");
    }
}
