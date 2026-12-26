//! Managed.cs and ManagedCommand.cs: `rinkside-relay --managed --port <1-65535> --max-players
//! <1-12> [--tps n] [--log-level 0-6] [--game-id n]`, a child of rinkside-node (contract B):
//! JSON lines on stdin, events on stdout (flushed, one lock), the log on stderr only.

use crate::dedicated::{Dedicated, Events, Handle};
use crate::json;
use crate::log::{self, Level};
use crate::telemetry::sink::{Piped, Uploader};
use serde_json::Value;
use std::io::{BufRead, Write};
use std::sync::{Arc, Condvar, Mutex};
use std::time::Duration;

pub const EXIT_OK: i32 = 0;
pub const EXIT_BAD_ARGS: i32 = 2;
pub const EXIT_BIND_FAILED: i32 = 3;
pub const EXIT_STOP_TIMEOUT: i32 = 4;
// The node expects an exit within 2 s of stop; leave room for the exit itself.
const STOP_GRACE_MS: u64 = 1500;
pub const STOP_GRACE: Duration = Duration::from_millis(STOP_GRACE_MS);
pub const PLAY_STARTED: &str = r#"{"ev":"play_started"}"#;
pub const STOPPED: &str = r#"{"ev":"stopped"}"#;

static STDOUT: Mutex<()> = Mutex::new(());

fn emit(line: &str) {
    let _g = STDOUT.lock().unwrap();
    let mut out = std::io::stdout().lock();
    let _ = out.write_all(line.as_bytes());
    let _ = out.write_all(b"\n");
    let _ = out.flush();
}

pub struct Args {
    pub port: u16,
    pub max: usize,
    pub tps: u32,
    pub log_level: u8,
    pub game: u64,
}

/// args[0] is "--managed". Any bad, missing or unknown flag is an error.
pub fn parse(args: &[String]) -> Result<Args, String> {
    let (mut port, mut max) = (None, None);
    let (mut tps, mut log_level, mut game) = (30u32, 2u8, 0u64);
    let mut i = 1;
    while i < args.len() {
        let Some(value) = args.get(i + 1).and_then(|v| v.trim().parse::<i64>().ok()) else {
            return Err(format!("{} needs a number", args[i]));
        };
        match args[i].as_str() {
            "--port" if (1..=65535).contains(&value) => port = Some(value as u16),
            "--max-players" if (1..=12).contains(&value) => max = Some(value as usize),
            "--tps" if (1..=i32::MAX as i64).contains(&value) => tps = value as u32,
            "--log-level" if (0..=6).contains(&value) => log_level = value as u8,
            "--game-id" if value > 0 => game = value as u64,
            _ => return Err(format!("bad argument {} {}", args[i], args[i + 1])),
        }
        i += 2;
    }
    match (port, max) {
        (Some(port), Some(max)) => Ok(Args { port, max, tps, log_level, game }),
        _ => Err("--port and --max-players are required".into()),
    }
}

pub enum Command {
    Join { id: u32, slot: u8, ip: String },
    Stop,
    Revoke(String),
    Kick(u8),
    /// Mid-match join: the spectator takes a position at a faceoff once its game is live, or not.
    Promote(String),
    CancelPromote(String),
    Invalid(&'static str),
}

pub fn command(line: &str) -> Command {
    let Ok(v) = serde_json::from_str::<Value>(line) else { return Command::Invalid("not JSON") };
    let Some(cmd) = v.as_object().and_then(|o| o.get("cmd")).and_then(|c| c.as_str()) else {
        return Command::Invalid("expected an object with a string cmd");
    };
    let u8_of = |k: &str| v.get(k).and_then(|x| x.as_u64()).filter(|x| *x <= 255).map(|x| x as u8);
    let str_of = |k: &str| v.get(k).and_then(|x| x.as_str()).filter(|s| !s.is_empty()).map(|s| s.to_string());
    match cmd {
        "stop" => Command::Stop,
        "revoke" => str_of("name").map(Command::Revoke).unwrap_or(Command::Invalid("revoke needs name (string)")),
        "promote" => str_of("name").map(Command::Promote).unwrap_or(Command::Invalid("promote needs name (string)")),
        "cancel_promote" => str_of("name").map(Command::CancelPromote).unwrap_or(Command::Invalid("cancel_promote needs name (string)")),
        "kick" => u8_of("slot").map(Command::Kick).unwrap_or(Command::Invalid("kick needs slot (u8)")),
        "join" => match (v.get("id").and_then(|x| x.as_u64()).filter(|x| *x <= u32::MAX as u64), u8_of("slot"), str_of("ip")) {
            (Some(id), Some(slot), Some(ip)) => Command::Join { id: id as u32, slot, ip },
            _ => Command::Invalid("join needs id (u32), slot (u8) and ip (string)"),
        },
        _ => Command::Invalid("unknown cmd"),
    }
}

pub fn ready(port: u16) -> String {
    format!(r#"{{"ev":"ready","port":{port}}}"#)
}

pub fn player_leaving(slot: u8) -> String {
    format!(r#"{{"ev":"player_leaving","slot":{slot}}}"#)
}

pub fn observer_hello(name: &str, ip: std::net::IpAddr) -> String {
    format!(r#"{{"ev":"observer_hello","name":{},"ip":{}}}"#, json::string(name), json::string(&ip.to_string()))
}

/// What a mid-match join tells the parent (promotion.rs).
pub fn mid_match(h: &Handle, emit: impl Fn(&str) + Clone + Send + Sync + 'static) {
    let (e, f) = (emit.clone(), emit.clone());
    h.on_mid_match(
        Box::new(move |name, text| emit(&format!(r#"{{"ev":"seat_request","name":{},"text":{}}}"#, json::string(name), json::string(text)))),
        Box::new(move |text| e(&format!(r#"{{"ev":"lineup","text":{}}}"#, json::string(text)))),
        Box::new(move |name| f(&format!(r#"{{"ev":"observer_loaded","name":{}}}"#, json::string(name)))),
    );
}

/// Any command but stop, answered through `emit`.
pub fn act(h: &Handle, c: Command, emit: &dyn Fn(&str)) {
    match c {
        Command::Stop => {}
        Command::Join { id, slot, ip } => {
            let ok = h.add_joining_player(slot, &ip);
            emit(&format!(r#"{{"ev":"join_result","id":{id},"ok":{ok}}}"#));
        }
        Command::Revoke(name) => {
            h.revoke_observer(&name);
            emit(&format!(r#"{{"ev":"revoked","name":{}}}"#, json::string(&name)));
        }
        Command::Kick(slot) => {
            h.kick_by_vote(slot);
            emit(&format!(r#"{{"ev":"kicked","slot":{slot}}}"#));
        }
        Command::Promote(name) => {
            if !h.request_join(&name) {
                emit(&joined(&name, None));
            }
        }
        Command::CancelPromote(name) => h.cancel_join(&name),
        Command::Invalid(msg) => emit(&format!(r#"{{"ev":"error","msg":{}}}"#, json::string(msg))),
    }
}

pub fn joined(name: &str, slot: Option<u8>) -> String {
    format!(r#"{{"ev":"joined","name":{},"slot":{}}}"#, json::string(name), slot.map(|s| s.to_string()).unwrap_or("null".into()))
}

pub fn run(args: &[String]) -> i32 {
    let a = match parse(args) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("ERROR: {e}");
            return EXIT_BAD_ARGS;
        }
    };
    log::setup(a.log_level, true, None);
    // Test only (online/rust/crates/relay-harness): a managed relay posts its own telemetry.
    let telemetry = std::env::var("NHL_DEDICATED_TELEMETRY_URL").ok().filter(|u| !u.is_empty())
        .map(|url| Uploader::start(&url, std::env::var("NHL_DEDICATED_TELEMETRY_KEY").unwrap_or_default()));
    // Set by Blaze's provider when its telemetry is on.
    let piped = (telemetry.is_none() && std::env::var("NHL_DEDICATED_TELEMETRY_STDOUT").is_ok_and(|v| v == "1"))
        .then(|| Piped::start(|line| emit(&format!(r#"{{"ev":"telemetry","line":{}}}"#, json::string(line)))));
    let hello: crate::observer::stream::HelloFn = Box::new(|name, ip| emit(&observer_hello(name, ip)));
    let (relay, handle) = match Dedicated::new(a.tps, a.max, a.port, false, a.game, Some(hello), Default::default()) {
        Ok(r) => r,
        Err(e) => {
            crate::log!(Level::Error, "UDP bind on port {} failed: {e}", a.port);
            return EXIT_BIND_FAILED;
        }
    };
    mid_match(&handle, emit);
    // (stopped, stop requested)
    let state = Arc::new((Mutex::new((false, false)), Condvar::new()));
    let s = state.clone();
    let _ = relay.start(Events {
        leaving: Box::new(|slot| emit(&player_leaving(slot))),
        play_started: Box::new(|| emit(PLAY_STARTED)),
        joined: Box::new(|name, slot| emit(&joined(name, slot))),
        stopped: Box::new(move || {
            emit(STOPPED);
            s.0.lock().unwrap().0 = true;
            s.1.notify_all();
        }),
    });
    emit(&ready(a.port));
    crate::log!(Level::Info, "Managed relay: TPS {}, max players {}, port {}", a.tps, a.max, a.port);
    let (s, h) = (state.clone(), handle.clone());
    std::thread::Builder::new().name("StdinThread".into()).spawn(move || {
        let request_stop = || {
            s.0.lock().unwrap().1 = true;
            s.1.notify_all();
        };
        for line in std::io::stdin().lock().lines() {
            let Ok(line) = line else { break };
            match command(line.trim_end_matches('\r')) {
                Command::Stop => return request_stop(),
                c => act(&h, c, &emit),
            }
        }
        // EOF: the node closed stdin or died, so the relay must not outlive it.
        request_stop();
    }).unwrap();
    let (lock, cv) = &*state;
    let mut st = cv.wait_while(lock.lock().unwrap(), |s| !s.0 && !s.1).unwrap();
    let mut code = EXIT_OK;
    if !st.0 {
        drop(st);
        handle.stop();
        st = cv.wait_timeout_while(lock.lock().unwrap(), Duration::from_millis(STOP_GRACE_MS), |s| !s.0).unwrap().0;
        if !st.0 {
            crate::log!(Level::Warn, "Stop requested but the relay did not stop within {STOP_GRACE_MS} ms; exiting anyway");
            code = EXIT_STOP_TIMEOUT;
        }
    }
    drop(st);
    if let Some((h, end)) = telemetry {
        Uploader::end(h, end);
    }
    if let Some(p) = piped {
        p.end();
    }
    code
}
