//! Book file formats (docs/schema.md "Formats"): MIME types, extensions, `books.formats`.

/// Every format the desktop app stores in `books.format`, in the order the UI lists them.
pub const ALL: &[&str] = &["fb2", "epub", "pdf", "djvu", "mobi", "azw3", "rtf", "doc", "docx", "chm"];

/// MIME type of a downloaded file (`fb2` keeps its historical download type).
pub fn mime(format: &str) -> &'static str {
    match format {
        "fb2" => crate::api::FB2_MIME,
        "epub" => crate::api::EPUB_MIME,
        "pdf" => "application/pdf",
        "djvu" => "image/vnd.djvu",
        "mobi" => "application/x-mobipocket-ebook",
        "azw3" => "application/vnd.amazon.ebook",
        "rtf" => "application/rtf",
        "doc" => "application/msword",
        "docx" => "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
        "chm" => "application/vnd.ms-htmlhelp",
        _ => "application/octet-stream",
    }
}

/// MIME type in OPDS acquisition links (`fb2` uses the OPDS convention).
pub fn opds_mime(format: &str) -> &'static str {
    match format {
        "fb2" => "application/fb2+xml",
        other => mime(other),
    }
}

/// A format name is safe to use as a file extension / query value: `[a-z0-9]{1,10}`.
pub fn is_valid(format: &str) -> bool {
    !format.is_empty() && format.len() <= 10 && format.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit())
}

/// File extension (without the dot) for a format.
pub fn extension(format: &str) -> &str {
    if is_valid(format) {
        format
    } else {
        "bin"
    }
}

/// Whether covers can be read from this format (never open big PDFs etc. for a cover).
pub fn has_cover(format: &str) -> bool {
    matches!(format, "fb2" | "epub")
}

/// All formats of a book: `books.formats` (comma-separated, preference order) or just its own
/// `format`. The own format is always included.
pub fn list(format: &str, formats: Option<&str>) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    for f in formats.unwrap_or("").split(',') {
        let f = f.trim().to_ascii_lowercase();
        if is_valid(&f) && !out.contains(&f) {
            out.push(f);
        }
    }
    if !out.iter().any(|f| f == format) {
        out.insert(0, format.to_owned());
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_list() {
        assert_eq!(list("fb2", None), vec!["fb2"]);
        assert_eq!(list("epub", Some("epub,pdf")), vec!["epub", "pdf"]);
        assert_eq!(list("epub", Some(" EPUB , pdf,,pdf")), vec!["epub", "pdf"]);
        assert_eq!(list("pdf", Some("djvu")), vec!["pdf", "djvu"]);
        assert_eq!(extension("../x"), "bin");
        assert_eq!(mime("djvu"), "image/vnd.djvu");
    }
}
