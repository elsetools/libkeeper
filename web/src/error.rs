use axum::http::StatusCode;
use axum::response::{IntoResponse, Response};

use crate::library::BookError;

#[derive(Debug)]
pub struct AppError {
    pub status: StatusCode,
    pub message: String,
}

pub type AppResult<T> = Result<T, AppError>;

impl AppError {
    pub fn new(status: StatusCode, message: impl Into<String>) -> AppError {
        AppError { status, message: message.into() }
    }
    pub fn bad_request(e: impl std::fmt::Display) -> AppError {
        AppError::new(StatusCode::BAD_REQUEST, e.to_string())
    }
    pub fn not_found() -> AppError {
        AppError::new(StatusCode::NOT_FOUND, "not found")
    }
}

impl From<anyhow::Error> for AppError {
    fn from(e: anyhow::Error) -> AppError {
        tracing::error!("internal error: {e:#}");
        AppError::new(StatusCode::INTERNAL_SERVER_ERROR, "internal error")
    }
}

impl From<BookError> for AppError {
    fn from(e: BookError) -> AppError {
        match e {
            BookError::Forbidden(m) => {
                tracing::warn!("rejected book path: {m}");
                AppError::new(StatusCode::FORBIDDEN, "book file is outside the library")
            }
            BookError::NotFound(m) => {
                tracing::warn!("book file missing: {m}");
                AppError::new(StatusCode::NOT_FOUND, "book file not found")
            }
            BookError::Io(m) => {
                tracing::error!("book read error: {m}");
                AppError::new(StatusCode::INTERNAL_SERVER_ERROR, "cannot read book file")
            }
        }
    }
}

impl IntoResponse for AppError {
    fn into_response(self) -> Response {
        let body = serde_json::json!({ "error": self.message }).to_string();
        (self.status, [("content-type", "application/json")], body).into_response()
    }
}
