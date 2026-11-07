//! The `searchKey()` folding rule from docs/schema.md. Must be identical to the C++ side.

/// `lowercase(s)` (Unicode default mapping) with every 'ё' replaced by 'е'.
pub fn search_key(s: &str) -> String {
    s.to_lowercase().replace('\u{0451}', "\u{0435}")
}

/// Escape `\`, `%` and `_` for `LIKE ... ESCAPE '\'`.
pub fn escape_like(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 4);
    for c in s.chars() {
        if matches!(c, '\\' | '%' | '_') {
            out.push('\\');
        }
        out.push(c);
    }
    out
}

/// `%key%` pattern for a substring match.
pub fn contains_pattern(key: &str) -> String {
    format!("%{}%", escape_like(key))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn folds_yo() {
        assert_eq!(search_key("ЁлКа"), "елка");
    }

    #[test]
    fn escapes_like() {
        assert_eq!(escape_like(r"100%_\x"), r"100\%\_\\x");
    }
}
