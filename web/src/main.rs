use std::net::SocketAddr;

use anyhow::Context;
use clap::Parser;
use libkeeper_web::{config::Cli, router, AppState, Config};
use tracing_subscriber::EnvFilter;

#[tokio::main]
async fn main() {
    tracing_subscriber::fmt()
        .with_env_filter(EnvFilter::try_from_default_env().unwrap_or_else(|_| EnvFilter::new("info")))
        .init();
    if let Err(e) = run().await {
        eprintln!("libkeeper-web: error: {e:#}");
        std::process::exit(1);
    }
}

/// Before the rename the variables were FB2LIB_*; they still work when the new one is not set.
fn accept_old_env_names() {
    let old: Vec<(String, std::ffi::OsString)> =
        std::env::vars_os().filter_map(|(k, v)| Some((k.into_string().ok()?, v))).collect();
    for (key, value) in old {
        if let Some(rest) = key.strip_prefix("FB2LIB_") {
            let new = format!("LIBKEEPER_{rest}");
            if std::env::var_os(&new).is_none() {
                std::env::set_var(new, value);
            }
        }
    }
}

async fn run() -> anyhow::Result<()> {
    accept_old_env_names();
    let config = Config::from_cli(Cli::parse())?;
    let bind = config.bind;
    let state = AppState::new(config)?;
    if !state.auth.enabled() {
        tracing::warn!("no password configured: anyone who can reach {bind} can browse and download");
    }
    let app = router(state);
    let listener = tokio::net::TcpListener::bind(bind).await.with_context(|| format!("binding {bind}"))?;
    tracing::info!("listening on http://{bind}");
    axum::serve(listener, app.into_make_service_with_connect_info::<SocketAddr>())
        .with_graceful_shutdown(async {
            let _ = tokio::signal::ctrl_c().await;
        })
        .await?;
    Ok(())
}
