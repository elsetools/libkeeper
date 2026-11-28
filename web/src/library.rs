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
    let index = match zip.index_for_name(name) {
        Some(i) => Some(i),
        // Names not flagged as UTF-8 are decoded by the zip crate as CP437, but the desktop app
        // (ZipReader::decodeName) stores them as UTF-8 when valid, else CP866 — compare that way.
        None => (0..zip.len()).find(|&i| {
            zip.by_index_raw(i).map(|m| decode_member_name(m.name_raw()) == name).unwrap_or(false)
        }),
    };
    let Some(index) = index else {
        return Err(BookError::NotFound(format!("{what}: member {name:?} not found")));
    };
    let member = zip.by_index(index).map_err(|e| BookError::Io(format!("{what}: {e}")))?;
    read_limited(member, &format!("{what}::{name}"))
}

/// A zip member name as the desktop app decodes it when the UTF-8 flag is not set:
/// UTF-8 if the bytes are valid UTF-8, otherwise DOS Cyrillic (CP866).
pub(crate) fn decode_member_name(raw: &[u8]) -> std::borrow::Cow<'_, str> {
    match std::str::from_utf8(raw) {
        Ok(s) => std::borrow::Cow::Borrowed(s),
        Err(_) => encoding_rs::IBM866.decode_without_bom_handling(raw).0,
    }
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

    /// A zip with one stored member whose name is raw bytes without the UTF-8 flag.
    fn zip_with_raw_name(name: &[u8], data: &[u8]) -> Vec<u8> {
        let crc = {
            let mut c = 0xffff_ffffu32;
            for &b in data {
                c ^= b as u32;
                for _ in 0..8 {
                    c = if c & 1 != 0 { (c >> 1) ^ 0xedb8_8320 } else { c >> 1 };
                }
            }
            !c
        };
        let (n, len) = (name.len() as u16, data.len() as u32);
        let mut out = Vec::new();
        out.extend_from_slice(&0x0403_4b50u32.to_le_bytes());
        for v in [20u16, 0, 0, 0, 0] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for v in [crc, len, len] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&n.to_le_bytes());
        out.extend_from_slice(&0u16.to_le_bytes());
        out.extend_from_slice(name);
        out.extend_from_slice(data);
        let central = out.len() as u32;
        out.extend_from_slice(&0x0201_4b50u32.to_le_bytes());
        for v in [20u16, 20, 0, 0, 0, 0] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for v in [crc, len, len] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for v in [n, 0, 0, 0, 0] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&0u32.to_le_bytes());
        out.extend_from_slice(&0u32.to_le_bytes());
        out.extend_from_slice(name);
        let size = out.len() as u32 - central;
        out.extend_from_slice(&0x0605_4b50u32.to_le_bytes());
        for v in [0u16, 0, 1, 1] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        for v in [size, central] {
            out.extend_from_slice(&v.to_le_bytes());
        }
        out.extend_from_slice(&0u16.to_le_bytes());
        out
    }

    #[test]
    fn member_names_in_cp866_and_unflagged_utf8() {
        // "DOC/Бетон.pdf" in CP866 (DOS Cyrillic), no UTF-8 flag — as written by old Windows/DOS zippers.
        let mut cp866 = b"DOC/".to_vec();
        cp866.extend_from_slice(&[0x81, 0xa5, 0xe2, 0xae, 0xad]);
        cp866.extend_from_slice(b".pdf");
        let zip = zip_with_raw_name(&cp866, b"%PDF-1.4 test");
        let got = read_member(std::io::Cursor::new(zip), "DOC/Бетон.pdf", "t").unwrap();
        assert_eq!(got, b"%PDF-1.4 test");

        // UTF-8 bytes without the flag (many tools write these).
        let zip = zip_with_raw_name("книга.fb2".as_bytes(), b"<FictionBook/>");
        assert_eq!(read_member(std::io::Cursor::new(zip), "книга.fb2", "t").unwrap(), b"<FictionBook/>");

        let zip = zip_with_raw_name(b"a.fb2", b"x");
        assert!(matches!(read_member(std::io::Cursor::new(zip), "b.fb2", "t"), Err(BookError::NotFound(_))));
    }
}
