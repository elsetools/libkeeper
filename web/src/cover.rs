//! Cover images (docs/schema.md "Cover"): FB2 `<coverpage>` → `<binary>` and EPUB
//! `container.xml` → OPF → cover item.
//!
//! FB2 files may be in any 8-bit encoding (windows-1251, koi8-r, ...), but the markup that
//! matters here (tag names, ids, base64 text) is ASCII, so a byte-level tag scan is used
//! instead of a full XML parser. It also tolerates malformed body markup.

use base64::Engine;

use crate::library::{read_member, BookError};

/// A cover image ready to serve.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cover {
    pub data: Vec<u8>,
    pub mime: &'static str,
}

/// Raster formats we serve (never SVG/HTML: covers are served from our own origin).
pub fn sniff_image(data: &[u8]) -> Option<&'static str> {
    if data.starts_with(&[0xFF, 0xD8, 0xFF]) {
        Some("image/jpeg")
    } else if data.starts_with(b"\x89PNG\r\n\x1a\n") {
        Some("image/png")
    } else if data.starts_with(b"GIF87a") || data.starts_with(b"GIF89a") {
        Some("image/gif")
    } else if data.len() >= 12 && &data[0..4] == b"RIFF" && &data[8..12] == b"WEBP" {
        Some("image/webp")
    } else {
        None
    }
}

/// Extract the cover of a book file. `format` is `books.format`; only `fb2` and `epub` have
/// covers here (other formats: `None`, callers should not even read such files).
pub fn extract(data: &[u8], format: &str) -> Result<Option<Cover>, BookError> {
    let raw = match format {
        "epub" => epub_cover(data)?,
        "fb2" => fb2_cover(data),
        _ => None,
    };
    Ok(raw.and_then(|d| sniff_image(&d).map(|mime| Cover { data: d, mime })))
}

// ---------- byte-level tag scanner ----------

/// One start (or empty) tag: local name and raw attribute bytes.
struct Tag<'a> {
    start: usize,
    /// Index just after the closing `>`.
    end: usize,
    attrs: &'a [u8],
}

fn local(name: &[u8]) -> &[u8] {
    match name.iter().rposition(|&b| b == b':') {
        Some(i) => &name[i + 1..],
        None => name,
    }
}

fn is_name_byte(b: u8) -> bool {
    b.is_ascii_alphanumeric() || matches!(b, b':' | b'_' | b'-' | b'.') || b >= 0x80
}

/// Find the next start tag at or after `from` whose local name equals `name` (ASCII,
/// case-sensitive), skipping comments and closing tags.
fn next_tag<'a>(data: &'a [u8], from: usize, name: &[u8]) -> Option<Tag<'a>> {
    let mut i = from;
    while i < data.len() {
        let lt = i + data[i..].iter().position(|&b| b == b'<')?;
        let mut j = lt + 1;
        if data[j..].starts_with(b"!--") {
            i = match find(data, j, b"-->") {
                Some(e) => e + 3,
                None => return None,
            };
            continue;
        }
        let name_start = j;
        while j < data.len() && is_name_byte(data[j]) {
            j += 1;
        }
        let tag_name = &data[name_start..j];
        // Attribute section up to the closing '>' (quotes respected).
        let mut quote = 0u8;
        let mut k = j;
        while k < data.len() {
            let b = data[k];
            if quote != 0 {
                if b == quote {
                    quote = 0;
                }
            } else if b == b'"' || b == b'\'' {
                quote = b;
            } else if b == b'>' {
                break;
            }
            k += 1;
        }
        if k >= data.len() {
            return None;
        }
        if !tag_name.is_empty() && local(tag_name) == name {
            return Some(Tag { start: lt, end: k + 1, attrs: &data[j..k] });
        }
        i = if tag_name.is_empty() { lt + 1 } else { k + 1 };
    }
    None
}

fn find(data: &[u8], from: usize, needle: &[u8]) -> Option<usize> {
    if from >= data.len() {
        return None;
    }
    data[from..].windows(needle.len()).position(|w| w == needle).map(|p| p + from)
}

/// Position of the closing tag `</prefix:name>` at or after `from`.
fn closing_tag(data: &[u8], from: usize, name: &[u8]) -> Option<usize> {
    let mut i = from;
    loop {
        let p = find(data, i, b"</")?;
        let mut j = p + 2;
        let s = j;
        while j < data.len() && is_name_byte(data[j]) {
            j += 1;
        }
        if local(&data[s..j]) == name {
            return Some(p);
        }
        i = p + 2;
    }
}

/// Attributes as (local name, value with the basic XML entities decoded).
fn attributes(raw: &[u8]) -> Vec<(&[u8], String)> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < raw.len() {
        while i < raw.len() && !is_name_byte(raw[i]) {
            i += 1;
        }
        let s = i;
        while i < raw.len() && is_name_byte(raw[i]) {
            i += 1;
        }
        let name = &raw[s..i];
        while i < raw.len() && raw[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= raw.len() || raw[i] != b'=' {
            continue;
        }
        i += 1;
        while i < raw.len() && raw[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= raw.len() || !matches!(raw[i], b'"' | b'\'') {
            continue;
        }
        let q = raw[i];
        i += 1;
        let vs = i;
        while i < raw.len() && raw[i] != q {
            i += 1;
        }
        let value = String::from_utf8_lossy(&raw[vs..i.min(raw.len())]);
        out.push((local(name), unescape(&value)));
        i += 1;
    }
    out
}

fn unescape(s: &str) -> String {
    if !s.contains('&') {
        return s.to_owned();
    }
    s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&apos;", "'").replace("&amp;", "&")
}

fn attr(raw: &[u8], name: &str) -> Option<String> {
    attributes(raw).into_iter().find(|(n, _)| *n == name.as_bytes()).map(|(_, v)| v)
}

// ---------- FB2 ----------

fn fb2_cover(data: &[u8]) -> Option<Vec<u8>> {
    let cp = next_tag(data, 0, b"coverpage")?;
    let cp_end = closing_tag(data, cp.end, b"coverpage").unwrap_or(data.len());
    let img = next_tag(data, cp.end, b"image").filter(|t| t.start < cp_end)?;
    let href = attr(img.attrs, "href")?;
    let id = href.trim().strip_prefix('#')?.to_owned();
    if id.is_empty() {
        return None;
    }
    let mut from = cp_end;
    // Binaries normally follow the body; fall back to a scan from the start.
    for pass in 0..2 {
        if pass == 1 {
            from = 0;
        }
        let mut i = from;
        while let Some(t) = next_tag(data, i, b"binary") {
            i = t.end;
            if attr(t.attrs, "id").as_deref() != Some(id.as_str()) {
                continue;
            }
            if t.attrs.ends_with(b"/") {
                return None;
            }
            let end = closing_tag(data, t.end, b"binary").unwrap_or(data.len());
            return decode_base64(&data[t.end..end]);
        }
    }
    None
}

fn decode_base64(text: &[u8]) -> Option<Vec<u8>> {
    let clean: Vec<u8> = text
        .iter()
        .copied()
        .filter(|b| b.is_ascii_alphanumeric() || matches!(b, b'+' | b'/'))
        .collect();
    let engine = base64::engine::GeneralPurpose::new(
        &base64::alphabet::STANDARD,
        base64::engine::GeneralPurposeConfig::new()
            .with_decode_padding_mode(base64::engine::DecodePaddingMode::RequireNone)
            .with_decode_allow_trailing_bits(true),
    );
    engine.decode(&clean).ok().filter(|d| !d.is_empty())
}

// ---------- EPUB ----------

/// Resolve `href` (percent-encoded, relative to the OPF folder) to a zip member name.
fn resolve_href(opf_path: &str, href: &str) -> Option<String> {
    let href = href.split(['#', '?']).next().unwrap_or("");
    let href = percent_encoding::percent_decode_str(href).decode_utf8().ok()?;
    let mut parts: Vec<&str> = match opf_path.rsplit_once('/') {
        Some((dir, _)) if !href.starts_with('/') => dir.split('/').filter(|s| !s.is_empty()).collect(),
        _ => Vec::new(),
    };
    for seg in href.split('/') {
        match seg {
            "" | "." => {}
            ".." => {
                parts.pop()?;
            }
            s => parts.push(s),
        }
    }
    (!parts.is_empty()).then(|| parts.join("/"))
}

fn epub_member(data: &[u8], name: &str) -> Result<Option<Vec<u8>>, BookError> {
    match read_member(std::io::Cursor::new(data), name, "epub") {
        Ok(d) => Ok(Some(d)),
        Err(BookError::NotFound(_)) => Ok(None),
        Err(e) => Err(e),
    }
}

fn epub_cover(data: &[u8]) -> Result<Option<Vec<u8>>, BookError> {
    let Some(container) = epub_member(data, "META-INF/container.xml")? else { return Ok(None) };
    let Some(opf_path) = next_tag(&container, 0, b"rootfile").and_then(|t| attr(t.attrs, "full-path")) else {
        return Ok(None);
    };
    let Some(opf) = epub_member(data, opf_path.trim_start_matches('/'))? else { return Ok(None) };

    let mut items: Vec<(String, String, String)> = Vec::new(); // (id, href, properties)
    let mut i = 0;
    while let Some(t) = next_tag(&opf, i, b"item") {
        i = t.end;
        let a = attributes(t.attrs);
        let get = |n: &str| a.iter().find(|(k, _)| *k == n.as_bytes()).map(|(_, v)| v.clone()).unwrap_or_default();
        items.push((get("id"), get("href"), get("properties")));
    }
    let mut meta_cover = None;
    let mut i = 0;
    while let Some(t) = next_tag(&opf, i, b"meta") {
        i = t.end;
        if attr(t.attrs, "name").as_deref() == Some("cover") {
            meta_cover = attr(t.attrs, "content");
            break;
        }
    }
    let item = items
        .iter()
        .find(|(_, _, p)| p.split_ascii_whitespace().any(|w| w == "cover-image"))
        .or_else(|| meta_cover.as_ref().and_then(|c| items.iter().find(|(id, _, _)| id == c)));
    let Some((_, href, _)) = item else { return Ok(None) };
    let Some(member) = resolve_href(&opf_path, href) else { return Ok(None) };
    epub_member(data, &member)
}

#[cfg(test)]
mod tests {
    use super::*;

    const JPEG: &[u8] = &[0xFF, 0xD8, 0xFF, 0xE0, 0, 0x10, b'J', b'F', b'I', b'F', 0, 1, 2, 3];

    #[test]
    fn fb2_cover_any_prefix_and_8bit_text() {
        let b64 = base64::engine::general_purpose::STANDARD.encode(JPEG);
        let mut doc = b"<?xml version=\"1.0\" encoding=\"windows-1251\"?>\n<FictionBook xmlns:xlink=\"http://www.w3.org/1999/xlink\">\
            <description><title-info><book-title>\xc2\xee\xe9\xed\xe0</book-title>\
            <coverpage><image xlink:href=\"#c.jpg\"/></coverpage></title-info></description>\
            <body><p>a < b</p></body>\
            <binary id=\"other\" content-type=\"image/png\">AAAA</binary>\n<binary content-type=\"image/jpeg\" id=\"c.jpg\">\n"
            .to_vec();
        for chunk in b64.as_bytes().chunks(5) {
            doc.extend_from_slice(chunk);
            doc.extend_from_slice(b"\r\n");
        }
        doc.extend_from_slice(b"</binary></FictionBook>");
        let c = extract(&doc, "fb2").unwrap().unwrap();
        assert_eq!(c.data, JPEG);
        assert_eq!(c.mime, "image/jpeg");
    }

    #[test]
    fn fb2_without_cover_or_with_non_image() {
        assert_eq!(extract(b"<FictionBook><description/></FictionBook>", "fb2").unwrap(), None);
        let doc = b"<coverpage><image l:href=\"#x\"/></coverpage><binary id=\"x\">PHN2Zz48L3N2Zz4=</binary>";
        assert_eq!(extract(doc, "fb2").unwrap(), None, "svg/html payloads are not served");
    }

    #[test]
    fn hrefs_resolve_relative_to_opf() {
        assert_eq!(resolve_href("OEBPS/content.opf", "images/a%20b.jpg").as_deref(), Some("OEBPS/images/a b.jpg"));
        assert_eq!(resolve_href("OEBPS/content.opf", "../cover.png").as_deref(), Some("cover.png"));
        assert_eq!(resolve_href("content.opf", "c.png").as_deref(), Some("c.png"));
        assert_eq!(resolve_href("content.opf", "../../x").as_deref(), None);
    }
}
