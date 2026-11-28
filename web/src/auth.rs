//! Optional single-password protection (HTTP Basic for OPDS/API clients, form + cookie for
//! browsers), a failed-login rate limit, CSRF checks and security headers.

use std::collections::{HashMap, HashSet};
use std::net::{IpAddr, SocketAddr};
use std::sync::Mutex;
use std::time::{Duration, Instant};

use axum::extract::{ConnectInfo, Request, State};
use axum::http::{header, HeaderMap, HeaderValue, Method, StatusCode};
use axum::middleware::Next;
use axum::response::{IntoResponse, Redirect, Response};
use base64::Engine;

use crate::AppState;

pub const SESSION_COOKIE: &str = "libkeeper_session";
const MAX_FAILURES: u32 = 10;
const FAILURE_WINDOW: Duration = Duration::from_secs(60);
const MAX_SESSIONS: usize = 10_000;

#[derive(Debug, PartialEq, Eq)]
pub enum AuthResult {
    Ok,
    /// No (valid) session and no credentials.
    Missing,
    /// Wrong Basic credentials were presented.
    WrongCredentials,
}

pub struct Auth {
    password: Option<String>,
    sessions: Mutex<HashSet<String>>,
    failures: Mutex<HashMap<IpAddr, (Instant, u32)>>,
}

/// Constant-time byte comparison.
fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

pub fn random_token() -> String {
    let mut buf = [0u8; 32];
    getrandom::fill(&mut buf).expect("OS random generator");
    buf.iter().map(|b| format!("{b:02x}")).collect()
}

/// Read one cookie from the request headers.
pub fn cookie(headers: &HeaderMap, name: &str) -> Option<String> {
    headers
        .get_all(header::COOKIE)
        .iter()
        .filter_map(|v| v.to_str().ok())
        .flat_map(|v| v.split(';'))
        .filter_map(|kv| kv.trim().split_once('='))
        .find(|(k, _)| *k == name)
        .map(|(_, v)| v.to_owned())
}

pub fn client_ip(req_ext: &axum::http::Extensions) -> Option<IpAddr> {
    req_ext.get::<ConnectInfo<SocketAddr>>().map(|c| c.0.ip())
}

impl Auth {
    pub fn new(password: Option<String>) -> Auth {
        Auth { password, sessions: Mutex::new(HashSet::new()), failures: Mutex::new(HashMap::new()) }
    }

    pub fn enabled(&self) -> bool {
        self.password.is_some()
    }

    pub fn check_password(&self, candidate: &str) -> bool {
        match &self.password {
            Some(p) => ct_eq(p.as_bytes(), candidate.as_bytes()),
            None => true,
        }
    }

    pub fn rate_limited(&self, ip: Option<IpAddr>) -> bool {
        let Some(ip) = ip else { return false };
        let mut f = self.failures.lock().unwrap();
        match f.get(&ip) {
            Some((start, n)) if start.elapsed() < FAILURE_WINDOW => *n >= MAX_FAILURES,
            Some(_) => {
                f.remove(&ip);
                false
            }
            None => false,
        }
    }

    pub fn record_failure(&self, ip: Option<IpAddr>) {
        let Some(ip) = ip else { return };
        let mut f = self.failures.lock().unwrap();
        if f.len() > 10_000 {
            f.retain(|_, (start, _)| start.elapsed() < FAILURE_WINDOW);
        }
        let e = f.entry(ip).or_insert((Instant::now(), 0));
        if e.0.elapsed() >= FAILURE_WINDOW {
            *e = (Instant::now(), 0);
        }
        e.1 += 1;
    }

    pub fn new_session(&self) -> String {
        let token = random_token();
        let mut s = self.sessions.lock().unwrap();
        if s.len() >= MAX_SESSIONS {
            s.clear();
        }
        s.insert(token.clone());
        token
    }

    pub fn end_session(&self, token: &str) {
        self.sessions.lock().unwrap().remove(token);
    }

    fn valid_session(&self, token: &str) -> bool {
        self.sessions.lock().unwrap().contains(token)
    }

    /// Whether the request carries valid credentials (always true without a password).
    pub fn authenticate(&self, headers: &HeaderMap) -> AuthResult {
        if self.password.is_none() {
            return AuthResult::Ok;
        }
        if let Some(tok) = cookie(headers, SESSION_COOKIE) {
            if self.valid_session(&tok) {
                return AuthResult::Ok;
            }
        }
        if let Some(v) = headers.get(header::AUTHORIZATION).and_then(|v| v.to_str().ok()) {
            if let Some(b64) = v.strip_prefix("Basic ").or_else(|| v.strip_prefix("basic ")) {
                let text = base64::engine::general_purpose::STANDARD
                    .decode(b64.trim())
                    .ok()
                    .and_then(|d| String::from_utf8(d).ok())
                    .unwrap_or_default();
                let pass = text.split_once(':').map(|(_, p)| p).unwrap_or("");
                return if self.check_password(pass) { AuthResult::Ok } else { AuthResult::WrongCredentials };
            }
        }
        AuthResult::Missing
    }
}

/// The path inside a collection: `/c/<id>/opds` → `/opds` (unchanged without the prefix).
fn collection_path(path: &str) -> &str {
    match path.strip_prefix("/c/").and_then(|rest| rest.find('/').map(|i| &rest[i..])) {
        Some(inner) => inner,
        None if path.starts_with("/c/") => "/",
        None => path,
    }
}

fn is_public(path: &str) -> bool {
    collection_path(path) == "/health" || path == "/login" || path.starts_with("/static/")
}

fn wants_html(path: &str, headers: &HeaderMap) -> bool {
    let path = collection_path(path);
    if path.starts_with("/opds") || path.starts_with("/api/") {
        return false;
    }
    headers
        .get(header::ACCEPT)
        .and_then(|v| v.to_str().ok())
        .is_some_and(|a| a.contains("text/html"))
}

pub fn unauthorized() -> Response {
    (
        StatusCode::UNAUTHORIZED,
        [(header::WWW_AUTHENTICATE, HeaderValue::from_static("Basic realm=\"LibKeeper\", charset=\"UTF-8\""))],
        "authentication required\n",
    )
        .into_response()
}

pub fn too_many() -> Response {
    (StatusCode::TOO_MANY_REQUESTS, [(header::RETRY_AFTER, "60")], "too many failed login attempts\n").into_response()
}

/// Middleware: require the password for everything except /health, /login and /static.
pub async fn require_auth(State(state): State<AppState>, req: Request, next: Next) -> Response {
    let auth = &state.auth;
    if !auth.enabled() || is_public(req.uri().path()) {
        return next.run(req).await;
    }
    let ip = client_ip(req.extensions());
    if req.headers().contains_key(header::AUTHORIZATION) && auth.rate_limited(ip) {
        return too_many();
    }
    match auth.authenticate(req.headers()) {
        AuthResult::Ok => next.run(req).await,
        AuthResult::Missing => {
            if wants_html(req.uri().path(), req.headers()) && req.method() == Method::GET {
                let next_url = req.uri().path_and_query().map(|p| p.as_str()).unwrap_or("/");
                let target = format!(
                    "/login?next={}",
                    percent_encoding::utf8_percent_encode(next_url, percent_encoding::NON_ALPHANUMERIC)
                );
                Redirect::to(&target).into_response()
            } else {
                unauthorized()
            }
        }
        AuthResult::WrongCredentials => {
            auth.record_failure(ip);
            unauthorized()
        }
    }
}

/// Middleware: security headers on every response; reject cross-site state-changing requests.
pub async fn security(req: Request, next: Next) -> Response {
    if req.method() == Method::POST && is_cross_site(req.headers()) {
        return (StatusCode::FORBIDDEN, "cross-site request rejected\n").into_response();
    }
    let mut resp = next.run(req).await;
    let h = resp.headers_mut();
    h.insert("x-content-type-options", HeaderValue::from_static("nosniff"));
    h.insert("x-frame-options", HeaderValue::from_static("DENY"));
    h.insert("referrer-policy", HeaderValue::from_static("same-origin"));
    h.insert(
        "content-security-policy",
        HeaderValue::from_static(
            "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; \
             frame-ancestors 'none'; base-uri 'none'; form-action 'self'",
        ),
    );
    h.insert("cross-origin-opener-policy", HeaderValue::from_static("same-origin"));
    resp
}

fn is_cross_site(headers: &HeaderMap) -> bool {
    if let Some(site) = headers.get("sec-fetch-site").and_then(|v| v.to_str().ok()) {
        if site == "cross-site" || site == "same-site" {
            return true;
        }
    }
    if let Some(origin) = headers.get(header::ORIGIN).and_then(|v| v.to_str().ok()) {
        let host = headers.get(header::HOST).and_then(|v| v.to_str().ok()).unwrap_or("");
        let origin_host = origin.split_once("://").map(|(_, h)| h).unwrap_or(origin);
        if origin == "null" || origin_host != host {
            return true;
        }
    }
    false
}

/// Only allow local redirect targets after login.
pub fn safe_next(next: Option<&str>) -> String {
    match next {
        Some(n) if n.starts_with('/') && !n.starts_with("//") && !n.contains('\\') => n.to_owned(),
        _ => "/".to_owned(),
    }
}

pub fn session_cookie(token: &str) -> String {
    format!("{SESSION_COOKIE}={token}; Path=/; HttpOnly; SameSite=Strict; Max-Age=2592000")
}

pub fn clear_session_cookie() -> String {
    format!("{SESSION_COOKIE}=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0")
}
