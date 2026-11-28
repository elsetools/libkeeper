//! "Also in another collection": which books of one collection some other collection also has,
//! matched like the desktop app (src/collection_insights.cpp + src/book_matching.cpp): the same
//! normalized title and the same author key, so different files, formats and editions match;
//! a long title (12+ characters) also matches when one side has no author.
//! Built from all collections on first use and rebuilt when a database file changes.

use std::collections::hash_map::DefaultHasher;
use std::collections::HashSet;
use std::hash::{Hash, Hasher};
use std::path::PathBuf;
use std::sync::Arc;
use std::time::SystemTime;

use anyhow::{Context, Result};

use crate::db::Pool;

/// A title this long matches even when one side has no author (kLongTitle).
const LONG_TITLE: usize = 12;

type Signature = Vec<(Option<SystemTime>, u64, Option<SystemTime>, u64)>;

pub struct Insights {
    sources: Vec<(Arc<Pool>, PathBuf)>,
    cache: tokio::sync::Mutex<Option<(Signature, Arc<Vec<Arc<HashSet<i64>>>>)>>,
}

impl Insights {
    pub fn new(sources: Vec<(Arc<Pool>, PathBuf)>) -> Insights {
        Insights { sources, cache: tokio::sync::Mutex::new(None) }
    }

    pub fn available(&self) -> bool {
        self.sources.len() > 1
    }

    fn signature(&self) -> Signature {
        let stat = |p: &PathBuf| {
            std::fs::metadata(p).map(|m| (m.modified().ok(), m.len())).unwrap_or((None, 0))
        };
        self.sources
            .iter()
            .map(|(_, path)| {
                let (m, l) = stat(path);
                let mut wal = path.clone().into_os_string();
                wal.push("-wal");
                let (wm, wl) = stat(&PathBuf::from(wal));
                (m, l, wm, wl)
            })
            .collect()
    }

    /// Ids (in collection `index`) of books that another collection also has.
    pub async fn also_elsewhere(&self, index: usize) -> Result<Arc<HashSet<i64>>> {
        let mut cache = self.cache.lock().await;
        let sig = self.signature();
        if let Some((s, sets)) = cache.as_ref() {
            if *s == sig {
                return Ok(sets[index].clone());
            }
        }
        let pools: Vec<Arc<Pool>> = self.sources.iter().map(|(p, _)| p.clone()).collect();
        let started = std::time::Instant::now();
        let sets = tokio::task::spawn_blocking(move || build(&pools)).await.context("insights task panicked")??;
        tracing::info!("also-in-another-collection sets built in {} ms", started.elapsed().as_millis());
        let sets = Arc::new(sets.into_iter().map(Arc::new).collect::<Vec<_>>());
        let result = sets[index].clone();
        *cache = Some((sig, sets));
        Ok(result)
    }
}

struct Entry {
    title: u64,
    author: u64, // 0 = no author
    source: usize,
    long_title: bool,
    id: i64,
}

fn hash(s: &str) -> u64 {
    let mut h = DefaultHasher::new();
    s.hash(&mut h);
    h.finish().max(1)
}

fn build(pools: &[Arc<Pool>]) -> Result<Vec<HashSet<i64>>> {
    let mut entries = Vec::new();
    for (source, pool) in pools.iter().enumerate() {
        pool.with_conn(|c| {
            let mut stmt = c.prepare("SELECT id, title, author FROM books WHERE format_of IS NULL")?;
            let mut rows = stmt.query([])?;
            while let Some(r) = rows.next()? {
                let id: i64 = r.get(0)?;
                let title: Option<String> = r.get(1)?;
                let normalized = normalized_title(title.as_deref().unwrap_or(""));
                if normalized.is_empty() {
                    continue;
                }
                let t = hash(&normalized);
                let long_title = normalized.chars().count() >= LONG_TITLE;
                let authors = author_keys(r.get::<_, Option<String>>(2)?.as_deref().unwrap_or(""));
                if authors.is_empty() {
                    entries.push(Entry { title: t, author: 0, source, long_title, id });
                }
                for a in authors {
                    entries.push(Entry { title: t, author: hash(&a), source, long_title, id });
                }
            }
            Ok(())
        })?;
    }
    entries.sort_by_key(|e| (e.title, e.source));
    let mut matched: Vec<HashSet<i64>> = vec![HashSet::new(); pools.len()];
    let mut begin = 0;
    while begin < entries.len() {
        let mut end = begin + 1;
        while end < entries.len() && entries[end].title == entries[begin].title {
            end += 1;
        }
        if entries[begin].source != entries[end - 1].source {
            for i in begin..end {
                let a = &entries[i];
                if matched[a.source].contains(&a.id) {
                    continue;
                }
                let found = entries[begin..end].iter().any(|b| b.source != a.source && entries_match(a, b));
                if found {
                    matched[a.source].insert(a.id);
                }
            }
        }
        begin = end;
    }
    Ok(matched)
}

fn entries_match(a: &Entry, b: &Entry) -> bool {
    if a.author != 0 && b.author != 0 {
        a.author == b.author
    } else {
        a.long_title && b.long_title
    }
}

/// Lower case with ё → е (BookMatching foldCase).
fn fold_case(s: &str) -> String {
    s.to_lowercase().replace('ё', "е")
}

/// BookMatching::normalizedTitle: lower case, ё→е, bracketed tags removed, punctuation and
/// repeated spaces collapsed, a trailing year dropped.
pub fn normalized_title(title: &str) -> String {
    let text: Vec<char> = fold_case(title).replace('\u{1f}', " ").chars().collect();
    // Remove "[...]", "(...)", "{...}": an opening bracket, no closing one, then a closing one.
    let mut unbracketed = String::with_capacity(text.len());
    let mut i = 0;
    while i < text.len() {
        if matches!(text[i], '[' | '(' | '{') {
            if let Some(len) = text[i + 1..].iter().position(|c| matches!(c, ']' | ')' | '}')) {
                i += len + 2;
                continue;
            }
        }
        unbracketed.push(text[i]);
        i += 1;
    }
    let mut cleaned = String::with_capacity(unbracketed.len());
    let mut space = true;
    for ch in unbracketed.chars() {
        if ch.is_alphanumeric() {
            cleaned.push(ch);
            space = false;
        } else if !space {
            cleaned.push(' ');
            space = true;
        }
    }
    let cleaned = cleaned.trim();
    // Trailing " 1500".." 2099".
    let chars: Vec<char> = cleaned.chars().collect();
    let n = chars.len();
    if n >= 5 && chars[n - 5] == ' ' && chars[n - 4..].iter().all(|c| c.is_ascii_digit()) {
        let first_two: String = chars[n - 4..n - 2].iter().collect();
        if matches!(first_two.as_str(), "15" | "16" | "17" | "18" | "19" | "20") {
            return chars[..n - 5].iter().collect::<String>().trim().to_owned();
        }
    }
    cleaned.to_owned()
}

fn is_patronymic(token: &str) -> bool {
    const ENDINGS: [&str; 11] = ["ович", "евич", "овна", "евна", "ична", "інічна", "авіч", "евіч", "аўна", "еўна", "ьич"];
    token.chars().count() >= 6 && ENDINGS.iter().any(|e| token.ends_with(e))
}

/// BookMatching::authorKeys for a ", "-joined author list.
pub fn author_keys(joined: &str) -> Vec<String> {
    let mut parts: Vec<String> = joined.split(',').map(|p| p.trim().to_owned()).filter(|p| !p.is_empty()).collect();
    // "Smith, John" (one author surname-first) vs "A, B" (two authors): single words are joined back.
    if parts.len() == 2 && !parts[0].contains(' ') && !parts[1].contains(' ') {
        parts = vec![parts.join(" ")];
    }
    let mut keys: Vec<String> = Vec::new();
    for author in parts {
        let mut tokens: Vec<String> = Vec::new();
        let mut token = String::new();
        let folded = fold_case(&author);
        let flush = |token: &mut String, tokens: &mut Vec<String>| {
            if token.chars().count() > 1 && !is_patronymic(token) {
                tokens.push(std::mem::take(token));
            } else {
                token.clear();
            }
        };
        for ch in folded.chars() {
            if ch.is_alphabetic() {
                token.push(ch);
            } else {
                flush(&mut token, &mut tokens);
            }
        }
        flush(&mut token, &mut tokens);
        if tokens.is_empty() {
            continue;
        }
        tokens.sort();
        tokens.dedup();
        let key = tokens.join(" ");
        if !keys.contains(&key) {
            keys.push(key);
        }
    }
    keys
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn titles_like_desktop() {
        assert_eq!(normalized_title("Брюс Ли. Я никогда не сдамся [litres]"), "брюс ли я никогда не сдамся");
        assert_eq!(normalized_title("Ёлка (1) — сказка 2001"), "елка сказка");
        assert_eq!(normalized_title("1984"), "1984");
        assert_eq!(normalized_title("War and Peace (unclosed"), "war and peace unclosed");
    }

    #[test]
    fn authors_like_desktop() {
        assert_eq!(author_keys("Иван Иванов"), vec!["иван иванов"]);
        assert_eq!(author_keys("Иванов Иван Иванович"), vec!["иван иванов"]);
        assert_eq!(author_keys("ИВАНОВ, Иван"), vec!["иван иванов"]);
        assert_eq!(author_keys("Ilf Ilya, Petrov Evgeny"), vec!["ilf ilya", "evgeny petrov"]);
        assert_eq!(author_keys("A. B."), Vec::<String>::new());
    }
}
