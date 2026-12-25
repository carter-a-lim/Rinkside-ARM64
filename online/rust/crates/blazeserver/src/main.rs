//! rinkside-blaze: the Rust port of RinkSide's Blaze server (online/blazeserver), phase 4.2 of
//! documentation/servers/blaze-rust-port.md. Reads `zamboni-config.yml` from the working folder as
//! the C# server does, then runs the core server, the redirector (port 42124), presence and the
//! HTTP status API, with the PostgreSQL database (db/) when it is reachable.

mod api;
mod components;
mod config;
mod console;
mod db;
mod hut;
mod state;
mod links;
mod log;
mod net;

use std::net::{IpAddr, SocketAddr};
use std::sync::Arc;
use std::time::Duration;

use crate::components::util::SERVER_NAME;
use crate::config::Config;
use crate::state::Server;
use crate::log::{log_error, log_info, log_warn};
use crate::net::Role;

/// Xbox 360 clients reach the redirector on 42124.
const REDIRECTOR_PORT: u16 = 42124;
const CONFIG_FILE: &str = "zamboni-config.yml";

fn load_config() -> Result<(Config, Vec<String>), String> {
    match std::fs::read_to_string(CONFIG_FILE) {
        Ok(text) => Config::from_yaml(&text).map_err(|e| format!("{CONFIG_FILE}: {e}")),
        // C# writes a default file here; this port runs on the defaults and says so.
        Err(_) => Ok((Config::default(), vec![])),
    }
}

/// `--check-config`: reads this folder's zamboni-config.yml, game-server-provider-config.yml and HUT yml
/// files as a start would, prints what it found, and exits (1 when one cannot be read) without opening a
/// port, a file or the database: a slot's config can be checked beside the server that runs it.
fn check_config() -> i32 {
    fn report(name: &str, file: &str, r: Result<Vec<String>, String>) -> bool {
        match r {
            Ok(unknown) => {
                println!("{name}: {}", if std::path::Path::new(file).exists() { "read" } else { "not found: the defaults" });
                unknown.iter().for_each(|k| println!("{name}: unknown key {k}, ignored"));
                true
            }
            Err(e) => {
                println!("{e}");
                false
            }
        }
    }
    const PROVIDER: &str = "game-server-provider-config.yml";
    let provider = std::fs::read_to_string(PROVIDER).ok()
        .map_or(Ok(vec![]), |t| config::LocalProvider::from_yaml(&t).map(|(_, u)| u).map_err(|e| format!("{PROVIDER}: {e}")));
    let ok = [
        report(CONFIG_FILE, CONFIG_FILE, load_config().map(|(_, u)| u)),
        report(PROVIDER, PROVIDER, provider),
        report("HUT (packs.yml, tournaments.yml, hut-config.yml)", "packs.yml", hut::config::load().map(|_| vec![])),
    ];
    i32::from(!ok.iter().all(|r| *r))
}

/// Ctrl-C or SIGTERM: the webhook's "stopping" event and what is queued go out (at most 3 s)
/// before the process ends. Without the event feed (no match server) the signals are left alone.
async fn stop_on_signal(srv: Arc<Server>) {
    if !srv.events.enabled() {
        return;
    }
    #[cfg(unix)]
    {
        let Ok(mut term) = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate()) else { return };
        tokio::select! {
            _ = tokio::signal::ctrl_c() => {}
            _ = term.recv() => {}
        }
    }
    #[cfg(not(unix))]
    if tokio::signal::ctrl_c().await.is_err() {
        return;
    }
    log_warn!("Program", "{SERVER_NAME} stopping (signal)");
    state::events::server(&srv, "Blaze stopping", "signal");
    state::events::flush(&srv, Duration::from_secs(3)).await;
    std::process::exit(0);
}

fn main() {
    if std::env::args().any(|a| a == "--check-config") {
        std::process::exit(check_config());
    }
    let (cfg, unknown) = match load_config() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("{e}");
            std::process::exit(1);
        }
    };
    let prefix = if cfg.redirector_only { "redirector-".to_string() } else if cfg.slot.is_empty() { String::new() } else { format!("{}-", cfg.slot) };
    log::setup(&cfg.log_level, &prefix);
    if !std::path::Path::new(CONFIG_FILE).exists() {
        log_warn!("Program", "{CONFIG_FILE} not found: running on the defaults");
    }
    for k in unknown {
        log_warn!("Program", "{CONFIG_FILE}: unknown key {k} ignored");
    }
    let game_server_ip = if cfg.core_server_ip == "auto" {
        // As C#: asked of an outside service only when CoreServerIp is auto.
        match ureq::get("https://checkip.amazonaws.com/").timeout(Duration::from_secs(10)).call().map_err(|e| e.to_string()).and_then(|r| r.into_string().map_err(|e| e.to_string())) {
            Ok(ip) => ip.trim().to_string(),
            Err(e) => {
                log_error!("Program", "CoreServerIp auto: public address lookup failed: {e}");
                std::process::exit(1);
            }
        }
    } else {
        cfg.core_server_ip.clone()
    };
    let listen_ip: IpAddr = match cfg.listen_ip.parse() {
        Ok(ip) => ip,
        Err(_) => {
            log_error!("Program", "ListenIp {:?} is not an address", cfg.listen_ip);
            std::process::exit(1);
        }
    };
    let api_port: u16 = cfg.api_server_port.trim().parse().unwrap_or(8082);
    if std::path::Path::new(&cfg.cert_path).exists() {
        // C# would force SSL (SSLv3 / TLS 1.0 for the Xbox) on the redirector with it.
        log_warn!("Program", "{}: certificates are not supported; the redirector stays plain TCP", cfg.cert_path);
    }
    let redirector_only = cfg.redirector_only;
    let host_redirector = cfg.host_redirector_instance;
    let core_port = cfg.core_server_port;

    let rt = tokio::runtime::Builder::new_multi_thread().enable_all().build().expect("tokio runtime");
    let code = rt.block_on(async move {
        // The redirector alone needs no database (C# opens it in every role).
        let db = if redirector_only { None } else { db::Db::open(&cfg.database_connection_string, !cfg.slot.is_empty()).await };
        if !cfg.slot.is_empty() && db.is_none() {
            log_error!("Program", "slot without a database: its game ids repeat the other slot's");
        }
        let hut = match &db {
            Some(db) => hut::start(db, &cfg).await,
            None => None,
        };
        let srv = Arc::new(Server::new(cfg, game_server_ip, db));
        if let Some(h) = hut {
            let _ = srv.hut.set(h);
        }
        let mut tasks = Vec::new();
        let redirector = SocketAddr::new(listen_ip, REDIRECTOR_PORT);
        if redirector_only {
            log_warn!("Program", "{SERVER_NAME} started: redirector only");
            return net::listen(srv, redirector, Role::Redirector, "RedirectorServer").await.map_or(1, |_| 0);
        }
        tasks.push(tokio::spawn(net::listen(srv.clone(), SocketAddr::new(listen_ip, core_port), Role::Core, "CoreServer")));
        tasks.push(tokio::spawn(api::listen(srv.clone(), SocketAddr::from(([0, 0, 0, 0], api_port)))));
        if host_redirector {
            tasks.push(tokio::spawn(net::listen(srv.clone(), redirector, Role::Redirector, "RedirectorServer")));
        }
        state::result_queue::resume(&srv);
        console::start(&srv);
        tokio::spawn(state::presence::run(srv.clone()));
        tokio::spawn(state::telemetry::run(srv.clone()));
        tokio::spawn(state::patch_notes::run(srv.clone()));
        state::events::start(&srv);
        tokio::spawn(state::drain::watch(srv.clone()));
        tokio::spawn(components::matchmaking::run(srv.clone()));
        tokio::spawn(components::game_lists::run(srv.clone()));
        tokio::spawn(components::rooms::run(srv.clone()));
        if let Err(e) = links::gameserver::start(&srv, listen_ip) {
            log_error!("Program", "game servers: {e}");
            return 1;
        }
        log_warn!("Program", "{SERVER_NAME} started");
        log_info!("Program", "core {listen_ip}:{core_port}, API 0.0.0.0:{api_port}{}", if host_redirector { ", redirector 42124" } else { "" });
        state::events::server(&srv, "Blaze started", &format!("core port {core_port}"));
        tokio::spawn(stop_on_signal(srv.clone()));
        // A listener that fails to bind ends the process (C# logs it and runs on without it).
        for t in tasks {
            if let Ok(Err(_)) = t.await {
                return 1;
            }
        }
        0
    });
    std::process::exit(code);
}
