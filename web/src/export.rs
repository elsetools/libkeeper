//! The export list: books gathered from searches and book pages ("Add to export list"), then
//! downloaded together from the Export page, as they are or converted, in one zip or as separate
//! files. Kept in a cookie per collection (`Path` = the collection's start page), so it needs no
//! server state and survives restarts.

use axum::http::HeaderMap;

/// Cookie name.
pub const COOKIE: &str = "lk_export";
/// Most books in the list (the cookie stays under the browsers' 4 KB limit).
pub const MAX_BOOKS: usize = 400;

/// Book ids in the list, in the order they were added.
pub fn read(headers: &HeaderMap) -> Vec<i64> {
    let mut ids: Vec<i64> = Vec::new();
    if let Some(v) = crate::auth::cookie(headers, COOKIE) {
        for id in v.split('.').filter_map(|s| s.parse::<i64>().ok()) {
            if !ids.contains(&id) && ids.len() < MAX_BOOKS {
                ids.push(id);
            }
        }
    }
    ids
}

/// `Set-Cookie` value for the list of the collection at `base` ("" or `/c/<id>`).
pub fn set_cookie(base: &str, ids: &[i64]) -> String {
    let path = if base.is_empty() { "/" } else { base };
    if ids.is_empty() {
        return format!("{COOKIE}=; Path={path}; Max-Age=0; SameSite=Lax; HttpOnly");
    }
    let v: Vec<String> = ids.iter().map(i64::to_string).collect();
    format!("{COOKIE}={}; Path={path}; Max-Age=31536000; SameSite=Lax; HttpOnly", v.join("."))
}

/// `ids` added at the end (no duplicates, at most MAX_BOOKS).
pub fn added(mut list: Vec<i64>, ids: &[i64]) -> Vec<i64> {
    for &id in ids {
        if !list.contains(&id) && list.len() < MAX_BOOKS {
            list.push(id);
        }
    }
    list
}

#[cfg(test)]
mod tests {
    use super::*;
    use axum::http::{header, HeaderValue};

    #[test]
    fn cookie_round_trip() {
        let mut h = HeaderMap::new();
        h.insert(header::COOKIE, HeaderValue::from_static("a=1; lk_export=5.3.x.5.9"));
        assert_eq!(read(&h), vec![5, 3, 9]);
        assert_eq!(added(vec![5, 3], &[3, 7]), vec![5, 3, 7]);
        assert!(set_cookie("/c/two", &[1, 2]).starts_with("lk_export=1.2; Path=/c/two;"));
        assert!(set_cookie("", &[]).contains("Path=/; Max-Age=0"));
        let full: Vec<i64> = (0..MAX_BOOKS as i64 + 50).collect();
        assert_eq!(added(Vec::new(), &full).len(), MAX_BOOKS);
    }
}
