//! W10: run `libkeeper --update <db>` as a child process and track its progress.
//! Only one run at a time.

use std::path::PathBuf;
use std::process::Stdio;
use std::sync::{Arc, Mutex};
use std::time::{SystemTime, UNIX_EPOCH};

use serde::Serialize;
use tokio::io::{AsyncBufReadExt, BufReader};
use tokio::process::Command;

const MAX_WARNINGS_KEPT: usize = 200;
const MAX_OTHER_LINES: usize = 50;

#[derive(Debug, Clone, Copy, Serialize, PartialEq, Eq, Default)]
#[serde(rename_all = "lowercase")]
pub enum Phase {
    #[default]
    Idle,
    Running,
    Done,
    Failed,
}

#[derive(Debug, Clone, Serialize, Default, PartialEq, Eq)]
pub struct DoneSummary {
    pub books: u64,
    pub files: u64,
    pub removed: u64,
    pub warnings: u64,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct UpdateStatus {
    pub phase: Phase,
    pub processed: u64,
    pub total: u64,
    pub started_at: Option<u64>,
    pub finished_at: Option<u64>,
    pub exit_code: Option<i32>,
    pub done: Option<DoneSummary>,
    /// Number of `WARNING` lines seen (only the first ones are kept in `warnings`).
    pub warning_count: u64,
    pub warnings: Vec<String>,
    /// Other stderr/stdout lines (errors etc.), last few.
    pub messages: Vec<String>,
    pub error: Option<String>,
}

#[derive(Debug, Clone, Copy, Default)]
pub struct UpdateOptions {
    pub retry_failed: bool,
    pub remove_missing: bool,
}

#[derive(Debug, PartialEq, Eq)]
pub enum StartError {
    Disabled,
    AlreadyRunning,
}

pub struct UpdateManager {
    bin: Option<PathBuf>,
    db: PathBuf,
    status: Arc<Mutex<UpdateStatus>>,
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

/// Parse a stdout line. Returns true if it was recognized.
pub fn apply_stdout_line(st: &mut UpdateStatus, line: &str) -> bool {
    let line = line.trim();
    if let Some(rest) = line.strip_prefix("PROGRESS ") {
        let mut it = rest.split_whitespace().map(str::parse::<u64>);
        if let (Some(Ok(a)), Some(Ok(b))) = (it.next(), it.next()) {
            st.processed = a;
            st.total = b;
            return true;
        }
    } else if let Some(rest) = line.strip_prefix("DONE") {
        let mut d = DoneSummary::default();
        for kv in rest.split_whitespace() {
            if let Some((k, v)) = kv.split_once('=') {
                let v = v.parse().unwrap_or(0);
                match k {
                    "books" => d.books = v,
                    "files" => d.files = v,
                    "removed" => d.removed = v,
                    "warnings" => d.warnings = v,
                    _ => {}
                }
            }
        }
        st.done = Some(d);
        return true;
    }
    false
}

fn push_other(st: &mut UpdateStatus, line: &str) {
    if line.trim().is_empty() {
        return;
    }
    if st.messages.len() >= MAX_OTHER_LINES {
        st.messages.remove(0);
    }
    st.messages.push(line.to_owned());
}

pub fn apply_stderr_line(st: &mut UpdateStatus, line: &str) {
    if let Some(w) = line.trim_end().strip_prefix("WARNING ") {
        st.warning_count += 1;
        if st.warnings.len() < MAX_WARNINGS_KEPT {
            st.warnings.push(w.to_owned());
        }
    } else {
        push_other(st, line);
    }
}

impl UpdateManager {
    pub fn new(bin: Option<PathBuf>, db: PathBuf) -> UpdateManager {
        UpdateManager { bin, db, status: Arc::new(Mutex::new(UpdateStatus::default())) }
    }

    pub fn configured(&self) -> bool {
        self.bin.is_some()
    }

    pub fn status(&self) -> UpdateStatus {
        self.status.lock().unwrap().clone()
    }

    pub fn start(&self, opts: UpdateOptions) -> Result<(), StartError> {
        let Some(bin) = self.bin.clone() else { return Err(StartError::Disabled) };
        {
            let mut st = self.status.lock().unwrap();
            if st.phase == Phase::Running {
                return Err(StartError::AlreadyRunning);
            }
            *st = UpdateStatus { phase: Phase::Running, started_at: Some(now()), ..Default::default() };
        }
        let mut cmd = Command::new(&bin);
        cmd.arg("--update").arg(&self.db);
        if opts.retry_failed {
            cmd.arg("--retry-failed");
        }
        if opts.remove_missing {
            cmd.arg("--remove-missing");
        }
        cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
        let status = Arc::clone(&self.status);
        let mut child = match cmd.spawn() {
            Ok(c) => c,
            Err(e) => {
                let mut st = status.lock().unwrap();
                st.phase = Phase::Failed;
                st.finished_at = Some(now());
                st.error = Some(format!("cannot start {}: {e}", bin.display()));
                return Ok(());
            }
        };
        tracing::info!("started {} --update {}", bin.display(), self.db.display());
        let stdout = child.stdout.take().expect("piped stdout");
        let stderr = child.stderr.take().expect("piped stderr");
        tokio::spawn(async move {
            let s1 = Arc::clone(&status);
            let out_task = tokio::spawn(async move {
                let mut lines = BufReader::new(stdout).lines();
                while let Ok(Some(line)) = lines.next_line().await {
                    let mut st = s1.lock().unwrap();
                    if !apply_stdout_line(&mut st, &line) {
                        push_other(&mut st, &line);
                    }
                }
            });
            let s2 = Arc::clone(&status);
            let err_task = tokio::spawn(async move {
                let mut lines = BufReader::new(stderr).lines();
                while let Ok(Some(line)) = lines.next_line().await {
                    apply_stderr_line(&mut s2.lock().unwrap(), &line);
                }
            });
            let _ = out_task.await;
            let _ = err_task.await;
            let result = child.wait().await;
            let mut st = status.lock().unwrap();
            st.finished_at = Some(now());
            match result {
                Ok(code) => {
                    st.exit_code = code.code();
                    st.phase = if code.success() { Phase::Done } else { Phase::Failed };
                }
                Err(e) => {
                    st.phase = Phase::Failed;
                    st.error = Some(e.to_string());
                }
            }
            tracing::info!("update finished: {:?} exit={:?}", st.phase, st.exit_code);
        });
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_cli_output() {
        let mut st = UpdateStatus::default();
        assert!(apply_stdout_line(&mut st, "PROGRESS 5 10"));
        assert_eq!((st.processed, st.total), (5, 10));
        assert!(apply_stdout_line(&mut st, "DONE books=7 files=3 removed=1 warnings=2"));
        assert_eq!(st.done, Some(DoneSummary { books: 7, files: 3, removed: 1, warnings: 2 }));
        assert!(!apply_stdout_line(&mut st, "hello"));
        apply_stderr_line(&mut st, "WARNING bad zip a.zip");
        apply_stderr_line(&mut st, "error: oops");
        assert_eq!(st.warnings, vec!["bad zip a.zip"]);
        assert_eq!(st.messages, vec!["error: oops"]);
    }
}
