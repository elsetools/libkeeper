//! Full-text search in the books' text (PDF / DjVu text layers), read from the index the desktop
//! app writes next to the library database: `<db>.fulltext.sqlite` (Tools → Full-text index).
//! Layout (src/fulltext_index.cpp): `docs(id, book_key, ...)` and an FTS5 table `pages(text)`
//! whose rowid is `(docs.id << 20) | page index`. The server only reads it.

use std::path::{Path, PathBuf};
use std::sync::Arc;

use anyhow::Result;

use crate::db::Pool;

/// rowid = (doc id << PAGE_BITS) | page (src/fulltext_index.cpp kPageBits).
const PAGE_BITS: u32 = 20;

pub struct FullText {
    pool: Arc<Pool>,
    pub path: PathBuf,
}

/// `<db>.fulltext.sqlite` for `<db>.sqlite` (FullTextIndex::indexPathFor).
pub fn index_path_for(db: &Path) -> PathBuf {
    let s = db.to_string_lossy();
    let base = if s.to_ascii_lowercase().ends_with(".sqlite") { &s[..s.len() - 7] } else { &s[..] };
    PathBuf::from(format!("{base}.fulltext.sqlite"))
}

impl FullText {
    /// Open the index of `db` read-only if the file exists and looks like one.
    pub fn open_for(db: &Path, immutable: bool) -> Option<FullText> {
        let path = index_path_for(db);
        if !path.is_file() {
            return None;
        }
        match Pool::open_unchecked(&path, immutable, 2) {
            Ok(pool) => {
                let ok = pool
                    .with_conn(|c| {
                        Ok(c.query_row(
                            "SELECT count(*) FROM sqlite_master WHERE name IN ('docs', 'pages')",
                            [],
                            |r| r.get::<_, i64>(0),
                        )? == 2)
                    })
                    .unwrap_or(false);
                if ok {
                    tracing::info!("full-text index: {}", path.display());
                    Some(FullText { pool, path })
                } else {
                    tracing::warn!("{} is not a libkeeper full-text index; ignored", path.display());
                    None
                }
            }
            Err(e) => {
                tracing::warn!("full-text index {}: {e:#}", path.display());
                None
            }
        }
    }

    /// `book_key`s of the books whose text matches `query` (desktop syntax: words, "phrases",
    /// -excluded, OR). Empty when the query has nothing searchable.
    pub async fn matching_keys(&self, query: &str) -> Result<Vec<String>> {
        let Some(m) = fts_query(query) else { return Ok(Vec::new()) };
        self.pool
            .run(move |c| {
                let sql = format!(
                    "SELECT book_key FROM docs WHERE id IN \
                     (SELECT DISTINCT rowid >> {PAGE_BITS} FROM pages WHERE pages MATCH ?1)"
                );
                let mut stmt = c.prepare(&sql)?;
                let keys = stmt.query_map([&m], |r| r.get::<_, String>(0))?.collect::<rusqlite::Result<Vec<_>>>()?;
                Ok(keys)
            })
            .await
    }
}

/// FullTextIndex::normalizeText for query terms: soft hyphens dropped, ё/Ё → е/Е,
/// whitespace and control characters collapsed to one space.
fn normalize_text(text: &str) -> String {
    let mut out = String::with_capacity(text.len());
    let mut space = true;
    for c in text.chars() {
        let c = match c {
            '\u{AD}' => continue,
            'ё' => 'е',
            'Ё' => 'Е',
            c => c,
        };
        if c.is_whitespace() || c.is_control() {
            if !space {
                out.push(' ');
                space = true;
            }
            continue;
        }
        out.push(c);
        space = false;
    }
    if out.ends_with(' ') {
        out.pop();
    }
    out
}

/// FullTextIndex::ftsQuery: user query → FTS5 MATCH expression (None = nothing searchable).
pub fn fts_query(user: &str) -> Option<String> {
    struct Term {
        text: String,
        phrase: bool,
        negative: bool,
        or: bool,
    }
    let chars: Vec<char> = user.chars().collect();
    let n = chars.len();
    let mut i = 0;
    let mut terms = Vec::new();
    while i < n {
        while i < n && chars[i].is_whitespace() {
            i += 1;
        }
        if i >= n {
            break;
        }
        let mut t = Term { text: String::new(), phrase: false, negative: false, or: false };
        if chars[i] == '-' && i + 1 < n && !chars[i + 1].is_whitespace() {
            t.negative = true;
            i += 1;
        }
        if matches!(chars[i], '"' | '\u{AB}' | '\u{201C}' | '\u{201E}') {
            i += 1;
            let start = i;
            while i < n && !matches!(chars[i], '"' | '\u{BB}' | '\u{201D}' | '\u{201C}') {
                i += 1;
            }
            t.text = chars[start..i].iter().collect();
            t.phrase = true;
            i += 1;
        } else {
            let start = i;
            while i < n && !chars[i].is_whitespace() {
                i += 1;
            }
            t.text = chars[start..i].iter().collect();
            t.or = t.text == "OR" && !t.negative;
        }
        // Something the tokenizer keeps must remain (letters / digits).
        if t.or || t.text.chars().any(char::is_alphanumeric) {
            terms.push(t);
        }
    }
    let quoted = |t: &Term| {
        let text = normalize_text(&t.text).replace('"', "\"\"");
        let letters = text.chars().filter(|c| c.is_alphanumeric()).count();
        // Prefix match for words; not for phrases or single letters (too many expansions).
        if !t.phrase && letters >= 2 {
            format!("\"{text}\"*")
        } else {
            format!("\"{text}\"")
        }
    };
    let mut positive: Vec<String> = Vec::new();
    let mut negative: Vec<String> = Vec::new();
    for (k, t) in terms.iter().enumerate() {
        if t.or {
            // Only between two positive terms.
            let next_ok = terms.get(k + 1).is_some_and(|x| !x.negative && !x.or);
            if !positive.is_empty() && next_ok && positive.last().map(String::as_str) != Some("OR") {
                positive.push("OR".into());
            }
            continue;
        }
        if t.negative {
            negative.push(quoted(t));
        } else {
            positive.push(quoted(t));
        }
    }
    if positive.is_empty() {
        return None;
    }
    let mut result = positive.join(" ");
    if !negative.is_empty() {
        result = format!("({result})");
        for t in negative {
            result.push_str(" NOT ");
            result.push_str(&t);
        }
    }
    Some(result)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn query_syntax_matches_desktop() {
        assert_eq!(fts_query("бетон раствор").as_deref(), Some("\"бетон\"* \"раствор\"*"));
        assert_eq!(fts_query("\"история бетона\" -цемент").as_deref(), Some("(\"история бетона\") NOT \"цемент\"*"));
        assert_eq!(fts_query("ёлка OR сосна").as_deref(), Some("\"елка\"* OR \"сосна\"*"));
        assert_eq!(fts_query("a").as_deref(), Some("\"a\""));
        assert_eq!(fts_query("OR -x"), None);
        assert_eq!(fts_query("  ...  "), None);
    }

    #[test]
    fn index_path() {
        assert_eq!(index_path_for(Path::new("/x/lib.sqlite")), PathBuf::from("/x/lib.fulltext.sqlite"));
        assert_eq!(index_path_for(Path::new("/x/lib.db")), PathBuf::from("/x/lib.db.fulltext.sqlite"));
    }
}
