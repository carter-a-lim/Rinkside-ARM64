//! Contract B: one ZamboniDedicated process per match, JSON lines on stdin/stdout
//! (documentation/servers/orchestrator-design.md section 5).

use crate::config;
use crate::log::emit;
use crate::node::{lock, Exit, Node, Start};
use serde_json::Value;
use std::collections::HashMap;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::Path;
use std::process::{Child, ChildStderr, ChildStdin, ChildStdout, Command, ExitStatus, Stdio};
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

const KILL_AFTER: Duration = Duration::from_secs(5);

pub struct Ctl {
    child: Mutex<Child>,
    stdin: Mutex<Option<ChildStdin>>,
}

pub struct Relay {
    pub ctl: Arc<Ctl>,
    /// Joins waiting for join_result, by id.
    pub joins: HashMap<u32, Sender<bool>>,
    /// Set until the relay is ready, exits or is abandoned.
    pub ready: Option<Sender<Start>>,
}

/// `tick_dir`: the relay writes its tick log there (NHL_DEDICATED_TICKLOG), for the node to ship.
/// `game_id`: Blaze's game id, which the relay needs to match observer tokens (`--game-id`).
/// NHL_DEDICATED_OBSERVER_KEY is not set here: the relay inherits the node's environment, and
/// `relay.env` overrides it, so it is the same value Blaze signs tokens with when set on the node.
pub fn spawn(
    cfg: &config::Relay,
    port: u16,
    max_players: i32,
    game_id: u64,
    tick_dir: Option<&Path>,
) -> io::Result<(Arc<Ctl>, ChildStdout, ChildStderr, u32)> {
    let mut cmd = Command::new(&cfg.command);
    cmd.args(&cfg.args)
        .args(["--managed", "--port", &port.to_string(), "--max-players", &max_players.to_string()])
        .envs(&cfg.env)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    // The relay rejects --game-id 0, and a game without an id has no observers anyway.
    if game_id > 0 {
        cmd.args(["--game-id", &game_id.to_string()]);
    }
    if let Some(dir) = &cfg.work_dir {
        cmd.current_dir(dir);
    }
    if let Some(dir) = tick_dir {
        cmd.env("NHL_DEDICATED_TICKLOG", dir);
    }
    let mut child = cmd.spawn()?;
    let (out, err, stdin) = (child.stdout.take().unwrap(), child.stderr.take().unwrap(), child.stdin.take());
    let pid = child.id();
    Ok((Arc::new(Ctl { child: Mutex::new(child), stdin: Mutex::new(stdin) }), out, err, pid))
}

/// One thread forwards stderr as relay_log; the other reads stdout events, then reaps.
pub fn watch(node: Arc<Node>, port: u16, tags: Value, out: ChildStdout, err: ChildStderr, ctl: Arc<Ctl>) {
    let log_tags = tags.clone();
    thread::spawn(move || {
        lines(err, |line| {
            let mut ev = log_tags.clone();
            ev["line"] = Value::String(line);
            emit("info", "relay_log", ev);
        })
    });
    thread::spawn(move || {
        lines(out, |line| {
            let v: Value = serde_json::from_str(&line).unwrap_or(Value::Null);
            match v["ev"].as_str() {
                Some("ready") => node.on_ready(port),
                Some("join_result") => {
                    if let Some(id) = v["id"].as_u64() {
                        node.on_join_result(port, id as u32, v["ok"] == true);
                    }
                }
                Some("player_leaving") => {
                    if let Some(slot) = v["slot"].as_u64().and_then(|s| u8::try_from(s).ok()) {
                        node.on_player_leaving(port, slot);
                    }
                }
                Some("play_started") => node.on_play_started(port),
                Some("observer_hello") => {
                    if let (Some(name), Some(ip)) = (v["name"].as_str(), v["ip"].as_str()) {
                        node.on_observer_hello(port, name, ip);
                    }
                }
                Some(t @ ("lineup" | "joined" | "seat_request" | "observer_loaded")) => node.forward(port, t, v.clone()),
                Some("telemetry") => node.telemetry(port, &v["line"]),
                Some("stopped") => {}
                Some("kicked") => {
                    let mut ev = tags.clone();
                    ev["slot"] = v["slot"].clone();
                    emit("info", "vote_kick", ev);
                }
                _ => {
                    let mut ev = tags.clone();
                    ev["line"] = Value::String(line);
                    emit("warn", "relay_log", ev);
                }
            }
        });
        // Stdout closed: the process is exiting. Poll so a kill can still take the lock.
        let exit = loop {
            match lock(&ctl.child).try_wait() {
                Ok(Some(s)) => break exit_of(s),
                Ok(None) => thread::sleep(Duration::from_millis(20)),
                Err(_) => break Exit { code: None, signal: None },
            }
        };
        node.on_exit(port, exit);
    });
}

/// Lossy, so one bad byte never stops a pipe from draining (a full pipe blocks the relay).
fn lines(r: impl Read, mut f: impl FnMut(String)) {
    let mut r = BufReader::new(r);
    let mut buf = Vec::new();
    while matches!(r.read_until(b'\n', &mut buf), Ok(n) if n > 0) {
        let line = String::from_utf8_lossy(&buf).trim_end().to_string();
        if !line.is_empty() {
            f(line);
        }
        buf.clear();
    }
}

fn exit_of(s: ExitStatus) -> Exit {
    #[cfg(unix)]
    let signal = std::os::unix::process::ExitStatusExt::signal(&s);
    #[cfg(not(unix))]
    let signal = None;
    Exit { code: s.code(), signal }
}

pub fn send(ctl: &Ctl, line: &Value) -> bool {
    match lock(&ctl.stdin).as_mut() {
        Some(w) => writeln!(w, "{line}").and_then(|_| w.flush()).is_ok(),
        None => false,
    }
}

/// `stop`, then EOF; killed if still running after 5 s.
pub fn stop(ctl: Arc<Ctl>) {
    // The timer starts first: a write to a hung relay's full pipe blocks until the kill.
    let killer = ctl.clone();
    thread::spawn(move || {
        thread::sleep(KILL_AFTER);
        kill(&killer);
    });
    send(&ctl, &serde_json::json!({"cmd": "stop"}));
    lock(&ctl.stdin).take();
}

pub fn kill(ctl: &Ctl) {
    let mut child = lock(&ctl.child);
    if let Ok(None) = child.try_wait() {
        let _ = child.kill();
    }
}
