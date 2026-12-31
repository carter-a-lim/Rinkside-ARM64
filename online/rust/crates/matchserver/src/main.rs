//! rinkside-match: RinkSide's match server, a drop-in port of online/matchserver/matchserver.py
//! (same flags, routes, answers and database). Module map and what is still a seam: README.md.
// Ported methods the seams will call (admin routes, the UDP tunnel, Discord) aren't called yet.
#![allow(dead_code)]

mod accounts;
mod admin;
mod card_bg;
mod cards;
mod chat;
mod cli;
mod db;
mod discord_auth;
mod discord_pictures;
mod discordbot;
mod discordbot_local;
mod error;
mod events;
mod files;
mod friends;
mod gmconnected;
mod handler;
mod http;
mod hut_pictures;
mod hut_site;
mod leaders;
mod listings;
mod log;
mod moderation;
mod name_color;
mod namefilter;
mod presence;
mod py;
mod pyjson;
mod ratelimit;
mod records;
mod release;
mod results;
mod restart;
mod spectate;
mod telemetry;
mod ticklogs;
mod tunnel;
mod tunnelsplit;
mod webhook;

use accounts::Accounts;
use error::Error;
use handler::App;
use std::path::{Path, PathBuf};
use std::process::exit;
use std::sync::Arc;

/// `pathlib.Path(p).resolve()`: absolute, links followed, the file need not exist.
fn resolve(p: &str) -> PathBuf {
    let path = Path::new(p);
    if let Ok(c) = path.canonicalize() {
        return c;
    }
    let abs = std::env::current_dir().map(|d| d.join(path)).unwrap_or_else(|_| path.to_path_buf());
    match (abs.parent().and_then(|d| d.canonicalize().ok()), abs.file_name()) {
        (Some(dir), Some(name)) => dir.join(name),
        _ => abs,
    }
}

fn restart_path(db: &str) -> PathBuf {
    let mut p = resolve(db).into_os_string();
    p.push(".restart");
    PathBuf::from(p)
}

/// A crash at startup, as Python's traceback exit.
fn fatal(what: &str, e: impl std::fmt::Debug) -> ! {
    eprintln!("{what}: {e:?}");
    exit(1)
}

fn read_trimmed(path: &str) -> String {
    match std::fs::read_to_string(path) {
        Ok(s) => py::strip(&s).to_string(),
        Err(e) => fatal(&format!("can't read {path}"), e),
    }
}

/// A key from its file, else from the environment.
fn secret(path: Option<&str>, env: &str) -> Option<String> {
    match path {
        Some(p) => Some(read_trimmed(p)).filter(|s| !s.is_empty()),
        None => std::env::var(env).ok().filter(|s| !s.is_empty()),
    }
}

/// The trimmed contents of an optional file that may be missing.
fn optional_file(path: Option<&str>) -> Option<String> {
    let p = path?;
    if !Path::new(p).is_file() {
        return None;
    }
    Some(read_trimmed(p)).filter(|s| !s.is_empty())
}

fn open_accounts(db: &str) -> Accounts {
    let opened = db::Db::open(db).and_then(|d| Accounts::open(Arc::new(d)));
    opened.unwrap_or_else(|e| fatal("database", e))
}

/// An ApiError of a one-shot command is argparse's error.
fn or_usage<T>(r: error::Result<T>) -> T {
    match r {
        Ok(v) => v,
        Err(Error::Api(_, m)) => cli::error(&m),
        Err(e) => fatal("error", e),
    }
}

fn main() {
    // glibc raises its mmap threshold to the largest block freed (up to 32 MB), so after the first
    // sign-in every scrypt's 16 MB came from, and stayed in, the hashing thread's arena: 48
    // sign-ins at once left 1.7 GB resident with the default arenas, 300 MB with
    // MALLOC_ARENA_MAX=2. A fixed 4 MB threshold maps each hash and unmaps it after: 200 MB
    // either way, for ~1 ms more a hash (of 35). Fixing it also fixes the trim threshold at
    // 128 KB, so every free trimmed and refaulted the heaps (public_reads +60 % CPU): 8 MB is the
    // twice-the-mmap-threshold glibc's own adjustment would pick.
    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    {
        extern "C" {
            fn mallopt(param: i32, value: i32) -> i32;
        }
        const M_TRIM_THRESHOLD: i32 = -1; // malloc.h
        const M_MMAP_THRESHOLD: i32 = -3;
        // SAFETY: called before any other thread exists; it only sets glibc malloc parameters.
        unsafe {
            mallopt(M_MMAP_THRESHOLD, 4 << 20);
            mallopt(M_TRIM_THRESHOLD, 8 << 20);
        }
    }
    let argv: Vec<String> = std::env::args().skip(1).collect();
    let args = cli::parse(&argv);
    log::set_verbose(args.flag("--verbose"));
    if args.flag("--test-tuning") {
        warn!("--test-tuning: TEST SETTINGS (weak password hashing, no /api/players or /api/online cache floor). Never use this in production.");
    }
    let db = args.or("--db", "matchserver.db");

    if let Some((username, role)) = args.pair("--set-role") {
        let name = or_usage(open_accounts(&db).set_role(username, if role == "none" { "" } else { role }));
        println!("{name}: {role}");
        return;
    }
    if let Some((username, state)) = args.pair("--set-verified") {
        if state != "on" && state != "off" {
            cli::error("--set-verified takes on or off");
        }
        let name = or_usage(open_accounts(&db).set_verified(username, state == "on"));
        println!("{name}: verified {state}");
        return;
    }
    if let Some(minutes) = args.announce_restart {
        let at = or_usage(restart::RestartWarning::new(Some(restart_path(&db))).set(&serde_json::json!(minutes)));
        match at {
            Some(at) => {
                let t = chrono::DateTime::from_timestamp(at.floor() as i64, 0).unwrap_or_default();
                println!("{}", t.format("servers restart at %H:%M:%S UTC"));
            }
            None => println!("restart warning taken back"),
        }
        return;
    }
    if let Some(username) = args.get("--ips") {
        let rep = or_usage(open_accounts(&db).ip_report(username));
        let seen = |t: &serde_json::Value| {
            chrono::DateTime::from_timestamp(t.as_f64().unwrap_or(0.0) as i64, 0).unwrap_or_default().format("%Y-%m-%d %H:%M").to_string()
        };
        println!("{} (Discord {})", rep["username"].as_str().unwrap_or(""), rep["discord_id"].as_str().unwrap_or("not linked"));
        let ips = rep["ips"].as_array().cloned().unwrap_or_default();
        for r in &ips {
            let also: Vec<&str> = r["also"].as_array().into_iter().flatten().filter_map(|o| o["username"].as_str()).collect();
            println!("  {:<40} {:<5} {} .. {} UTC  x{}  also: {}", r["ip"].as_str().unwrap_or(""), r["kind"].as_str().unwrap_or(""),
                     seen(&r["first_seen"]), seen(&r["last_seen"]), r["times"], if also.is_empty() { "-".to_string() } else { also.join(", ") });
        }
        if ips.is_empty() {
            println!("  no addresses logged yet");
        }
        return;
    }
    if let Some(username) = args.get("--reset-password") {
        let (name, temp) = or_usage(open_accounts(&db).admin_reset_password(username));
        println!("{name}: temporary password {temp} (they can change it in Settings)");
        return;
    }

    let mut server_key = args.get("--server-key").map(str::to_string);
    if let Some(f) = args.get("--server-key-file") {
        server_key = Some(read_trimmed(f));
    }
    let role = args.or("--role", "all");
    if role != "all" && server_key.as_deref().is_none_or(str::is_empty) {
        cli::error(&format!("--role {role} needs --server-key or --server-key-file"));
    }
    if role == "tunnel" {
        let api_url = args.get("--api-url").map(str::to_string).unwrap_or_else(|| format!("http://127.0.0.1:{}", args.http_port));
        tunnelsplit::run_tunnel(
            &args.or("--host", "0.0.0.0"),
            args.tunnel_port,
            &args.or("--control", "127.0.0.1:47802"),
            &api_url,
            server_key.as_deref().unwrap_or(""),
        );
    }

    let runtime = tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap_or_else(|e| fatal("tokio", e));
    runtime.block_on(serve(args, db, server_key, role));
}

async fn serve(args: cli::Args, db_path: String, server_key: Option<String>, role: String) {
    webhook::init(
        secret(args.get("--discord-webhook-file"), "RINKSIDE_DISCORD_WEBHOOK"),
        secret(args.get("--discord-chat-webhook-file"), "RINKSIDE_DISCORD_CHAT_WEBHOOK"),
        args.get("--public-url"),
    );
    let discord_secret = optional_file(args.get("--discord-secret-file"));
    let bot_token = optional_file(args.get("--discord-bot-token-file"));
    let staging_url = optional_file(args.get("--staging-url-file"));
    let observer_key = secret(args.get("--observer-key-file"), "RINKSIDE_OBSERVER_KEY");
    let rink_key = secret(args.get("--rink-key-file"), "RINKSIDE_RINK_KEY");
    let blaze_api = args.get("--blaze-api").map(str::to_string).or_else(|| std::env::var("RINKSIDE_BLAZE_API").ok());
    let public_url = args.get("--public-url");
    let client_id = args.get("--discord-client-id");
    let discord_api = match args.get("--discord-api-base").filter(|b| !b.is_empty()) {
        Some(base) => {
            let base = base.trim_end_matches('/').to_string();
            warn!("--discord-api-base: Discord calls go to {base} (a test stand-in)");
            base
        }
        None => discord_auth::DEFAULT_API_BASE.to_string(),
    };
    let web_root = files::web_root();
    let web_root = web_root.canonicalize().unwrap_or(web_root);

    let accounts = Arc::new(open_accounts(&db_path));
    {
        // off the start: ~2 ms a name
        let accounts = accounts.clone();
        std::thread::Builder::new().name("name-check".into()).spawn(move || accounts::warn_refused_names(&accounts)).ok();
    }
    let rink = spectate::RinkFeed::new(rink_key.as_deref());
    let discord = discord_auth::DiscordAuth::new(accounts.clone(), client_id, discord_secret.as_deref(), public_url, &discord_api);
    let pictures = discord_pictures::DiscordPictures::new(accounts.clone(), bot_token.clone(), &discord_api);
    let records = records::Records::open(accounts.clone()).unwrap_or_else(|e| fatal("database", e));
    let presence = Arc::new(presence::Presence::default());
    // The watchable games; asked of Blaze only while its presence report lists any game.
    let observers = spectate::Observers::new(blaze_api.as_deref(), observer_key.as_deref(), presence.clone());
    let otp_lines = spectate::OtpLines::new(blaze_api.as_deref(), observer_key.as_deref());
    let leaders = leaders::Leaders::new(blaze_api.as_deref(), observer_key.as_deref());
    let hut_site = hut_site::HutSite::new(blaze_api.as_deref(), observer_key.as_deref(), presence.clone());
    // The bot here unless it runs as a service of its own (rinkside-bot, --no-discord-bot).
    let bot_token_here = if args.flag("--no-discord-bot") { None } else { bot_token };
    let bot = discordbot::DiscordBot::new(client_id, bot_token_here, public_url, args.get("--discord-public-key"), &discord_api)
        .unwrap_or_else(|e| fatal("discord bot", e));
    let cards = cards::PlayerCards::new(public_url, &web_root);
    let friends = friends::Friends::open(accounts.clone()).unwrap_or_else(|e| fatal("database", e));
    let releases = release::ReleaseGate::new(args.get("--updates"));
    let mut udp = None;
    let tunnel: Arc<dyn tunnel::Tunnel> = if role == "api" {
        let urls: Vec<String> = args
            .or("--tunnel-url", "http://127.0.0.1:47802")
            .split(',')
            .map(|u| u.trim().to_string())
            .filter(|u| !u.is_empty())
            .collect();
        Arc::new(tunnelsplit::TunnelClient::new(urls, server_key.as_deref().unwrap_or(""), accounts.clone()))
    } else {
        let host = args.or("--host", "0.0.0.0");
        let t = tunnel::UdpTunnel::bind(&host, args.tunnel_port, presence.clone(), false)
            .unwrap_or_else(|e| fatal(&format!("can't bind udp {host}:{}", args.tunnel_port), e));
        udp = Some(t.clone());
        t
    };
    let db_dir = resolve(&db_path).parent().map(Path::to_path_buf).unwrap_or_default();
    let gmc = args.get("--gmc-template").map(|t| {
        let g = gmconnected::GmConnected::open(&db_dir.join("gmconnected.db"), t, accounts.clone())
            .unwrap_or_else(|e| fatal("GM Connected", e));
        // Leagues of a 30-team template start again on a 32-team one.
        g.restart_for_template().unwrap_or_else(|e| fatal("GM Connected", e));
        g
    });
    let telemetry_dir = args.get("--telemetry-dir");
    let telemetry = if telemetry_dir == Some("off") {
        None
    } else {
        let dir = telemetry_dir.map(PathBuf::from).unwrap_or_else(|| db_dir.join("telemetry"));
        telemetry::Telemetry::open(dir, args.telemetry_days)
    };
    let ticklogs = args.get("--node-keys").map(|keys| {
        let dir = args.get("--ticklog-dir").map(PathBuf::from).unwrap_or_else(|| db_dir.join("ticklogs"));
        let max = (args.ticklog_max_gb * 1024f64.powi(3)) as u64;
        // Python reads the keys at startup and won't start without them.
        ticklogs::TickLogs::open(dir, keys, args.ticklog_days, max).unwrap_or_else(|e| {
            error!("--node-keys: {e}");
            exit(1)
        })
    });
    // A restart announced before this one started has happened now.
    let restart = restart::RestartWarning::new(Some(restart_path(&db_path)));
    restart.clear();
    let admin = admin::AdminDashboard::open(accounts.clone(), presence.clone(), tunnel.clone(), args.get("--admins-file"))
        .unwrap_or_else(|e| fatal("database", e));
    let moderation = moderation::Moderation::open(accounts.clone(), args.get("--admins-file")).unwrap_or_else(|e| fatal("database", e));
    if let Some(t) = &udp {
        // a tunnel of its own: told of voice mutes as they change
        let t = t.clone();
        moderation.listen(move |muted| t.set_voice_muted(muted));
        moderation.refresh().unwrap_or_else(|e| fatal("database", e));
    }

    let host = args.or("--host", "0.0.0.0");
    let listener = tokio::net::TcpListener::bind((host.as_str(), args.http_port))
        .await
        .unwrap_or_else(|e| fatal(&format!("can't listen on {host}:{}", args.http_port), e));
    let http_port = listener.local_addr().map(|a| a.port()).unwrap_or(args.http_port);
    let league = if args.league_port != 0 {
        let l = tokio::net::TcpListener::bind((host.as_str(), args.league_port))
            .await
            .unwrap_or_else(|e| fatal(&format!("can't listen on {host}:{}", args.league_port), e));
        Some(l)
    } else {
        None
    };

    observers.start();
    if !observers.enabled() {
        info!("watcher lists are off (needs --blaze-api and --observer-key-file or RINKSIDE_OBSERVER_KEY)");
    }
    if !rink.enabled() {
        info!("the live rink is off (needs --rink-key-file or RINKSIDE_RINK_KEY)");
    }
    if !discord.configured() {
        info!("sign in with Discord is off (needs --public-url, --discord-client-id, --discord-secret-file)");
    }
    if !pictures.configured() {
        info!("Discord pictures refresh on Discord sign-in only (no --discord-bot-token-file)");
    }

    let (uploads, telemetry_posts, spectate_presses) = App::rate_limits();
    let app = Arc::new(App {
        accounts,
        records,
        friends,
        presence,
        chat: chat::GlobalChat::default(),
        releases,
        restart,
        tunnel,
        discord,
        pictures,
        bot,
        cards,
        gmc,
        telemetry,
        ticklogs,
        observers,
        otp_lines,
        leaders,
        hut_site,
        hut_pictures: Default::default(),
        rink,
        remote: spectate::RemoteSpectate::default(),
        admin,
        moderation,
        require_hwid: args.flag("--require-hwid"),
        server_key,
        rosters: args.get("--rosters").map(PathBuf::from),
        reports_dir: db_dir.join("reports"),
        web_root,
        upload_guard: args.or("--upload-guard", "on") == "on",
        staging_url,
        main_server_url: args.get("--main-server-url").filter(|u| !u.is_empty()).map(str::to_string),
        started: py::now(),
        caches: Default::default(),
        files: Default::default(),
        rosters_info: Default::default(),
        uploads,
        telemetry_posts,
        spectate_presses,
        server_posts: Default::default(),
    });

    let udp_port = udp.as_ref().map_or(args.tunnel_port, |t| t.port);
    if let Some(t) = udp {
        t.start(app.clone());
    }
    if app.pictures.configured() {
        let app = app.clone();
        std::thread::Builder::new().name("discord-pictures".into()).spawn(move || app.pictures.run()).ok();
    }
    if app.bot.enabled() {
        let app = app.clone();
        std::thread::Builder::new().name("discord-bot".into()).spawn(move || app.bot.setup()).ok();
    }
    {
        // Who's online, every SAMPLE_EVERY seconds, for the admin dashboard's charts.
        let app = app.clone();
        tokio::spawn(async move {
            let every = std::time::Duration::from_secs(admin::SAMPLE_EVERY);
            let mut tick = tokio::time::interval_at(tokio::time::Instant::now() + every, every);
            loop {
                tick.tick().await;
                if let Err(e) = app.admin.sample() {
                    error!("online sample: {e:?}");
                }
                app.moderation.voice_muted_ids(); // a mute or ban that ran out reaches the tunnel
            }
        });
    }
    if let Some(l) = league {
        tokio::spawn(http::serve(l, app.clone()));
    }
    if role == "api" {
        info!("http on :{http_port}, modes {}; tunnels at {}", records::MODES.join(", "), args.or("--tunnel-url", "http://127.0.0.1:47802"));
    } else {
        info!("http on :{http_port}, game tunnel on udp :{udp_port}, modes {}", records::MODES.join(", "));
    }
    events::server("Match server started", &format!("role {role}, http port {http_port}"));
    tokio::select! {
        _ = http::serve(listener, app) => {}
        _ = stop_signal(webhook::enabled()) => {}
    }
    if webhook::enabled() {
        // The stopping embed and what is still queued, for at most 3 s.
        events::server("Match server stopping", &format!("role {role}"));
        let _ = tokio::task::spawn_blocking(|| webhook::flush(std::time::Duration::from_secs(3))).await;
    }
}

/// Ctrl-C; with `term` (the webhook on, so its last embeds get out) also SIGTERM, which otherwise
/// ends the process at once.
async fn stop_signal(term: bool) {
    #[cfg(unix)]
    if term {
        if let Ok(mut t) = tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate()) {
            tokio::select! {
                _ = tokio::signal::ctrl_c() => {}
                _ = t.recv() => {}
            }
            return;
        }
    }
    let _ = term;
    let _ = tokio::signal::ctrl_c().await;
}
