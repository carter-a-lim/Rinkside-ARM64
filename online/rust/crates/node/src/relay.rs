//! Contract B: JSON lines on a relay's stdin/stdout (documentation/servers/orchestrator-design.md section 5),
//! one process per match, or many matches in one (`relay.hosts`, relay/src/host.rs: the same lines, each with its
//! match's port).

use crate::config;
use crate::log::emit;
use crate::node::{lock, Exit, Node, Start};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::path::Path;
use std::process::{Child, ChildStderr, ChildStdin, ChildStdout, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::Sender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

const KILL_AFTER: Duration = Duration::from_secs(5);

struct Process {
    child: Mutex<Child>,
    stdin: Mutex<Option<ChildStdin>>,
}

impl Process {
    fn new(cmd: &mut Command) -> io::Result<(Process, ChildStdout, ChildStderr)> {
        let mut child = cmd.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn()?;
        let (out, err, stdin) = (child.stdout.take().unwrap(), child.stderr.take().unwrap(), child.stdin.take());
        Ok((Process { child: Mutex::new(child), stdin: Mutex::new(stdin) }, out, err))
    }

    fn pid(&self) -> u32 {
        lock(&self.child).id()
    }

    fn send(&self, line: &Value) -> bool {
        match lock(&self.stdin).as_mut() {
            Some(w) => writeln!(w, "{line}").and_then(|_| w.flush()).is_ok(),
            None => false,
        }
    }

    /// Its stdout closed: it is exiting. Polls, so a kill can still take the lock.
    fn exit(&self) -> Exit {
        loop {
            match lock(&self.child).try_wait() {
                Ok(Some(s)) => return exit_of(s),
                Ok(None) => {}
                Err(_) => return Exit { code: None, signal: None },
            }
            thread::sleep(Duration::from_millis(20));
        }
    }

    fn kill(&self) {
        let mut child = lock(&self.child);
        if let Ok(None) = child.try_wait() {
            let _ = child.kill();
        }
    }
}

/// A process with many matches.
pub struct Host {
    process: Process,
    /// Its matches' ports, with their log tags.
    matches: Mutex<HashMap<u16, Value>>,
    /// Ended, or did not answer: gets no more matches.
    out: AtomicBool,
}

pub enum Ctl {
    Own(OwnCtl),
    Hosted { host: Arc<Host>, port: u16, open: Value },
}

pub struct OwnCtl(Process);

/// A process of its own's output, for `watch`.
pub type Pipes = Option<(ChildStdout, ChildStderr)>;

/// Starts a match's relay; its events come once `watch` is called.
pub fn start(node: &Arc<Node>, port: u16, max_players: i32, game_id: u64, tick_dir: Option<&Path>) -> io::Result<(Arc<Ctl>, Pipes, u32)> {
    let cfg = &node.cfg.relay;
    if cfg.hosts == 0 {
        return spawn(cfg, port, max_players, game_id, tick_dir);
    }
    let host = host(node)?;
    let mut open = json!({"cmd": "open", "max_players": max_players, "game_id": game_id});
    if let Some(dir) = tick_dir {
        open["ticklog"] = json!(dir);
    }
    let pid = host.process.pid();
    Ok((Arc::new(Ctl::Hosted { host, port, open }), None, pid))
}

/// The host with the fewest matches; a new one while there may be more and none is empty.
fn host(node: &Arc<Node>) -> io::Result<Arc<Host>> {
    let cfg = &node.cfg.relay;
    let mut hosts = lock(&node.hosts);
    hosts.retain(|h| !h.out.load(Ordering::SeqCst));
    let least = hosts.iter().map(|h| (lock(&h.matches).len(), h.clone())).min_by_key(|(n, _)| *n);
    if let Some((n, h)) = least {
        if n == 0 || hosts.len() >= cfg.hosts {
            return Ok(h);
        }
    }
    let mut cmd = Command::new(&cfg.command);
    cmd.args(&cfg.args).arg("--host").envs(&cfg.env);
    if let Some(dir) = &cfg.work_dir {
        cmd.current_dir(dir);
    }
    let (process, out, err) = Process::new(&mut cmd)?;
    let h = Arc::new(Host { process, matches: Mutex::default(), out: AtomicBool::new(false) });
    emit("info", "relay_host_started", json!({"pid": h.process.pid(), "hosts": hosts.len() + 1}));
    hosts.push(h.clone());
    let (node, host) = (node.clone(), h.clone());
    let logs = h.clone();
    thread::spawn(move || {
        lines(err, |line| {
            let (port, text) = line.split_once('|').and_then(|(p, t)| Some((p.parse::<u16>().ok()?, t))).unwrap_or((0, &line));
            let mut ev = lock(&logs.matches).get(&port).cloned().unwrap_or_else(|| json!({}));
            ev["line"] = json!(text);
            emit("info", "relay_log", ev);
        })
    });
    thread::spawn(move || {
        lines(out, |line| {
            let v: Value = serde_json::from_str(&line).unwrap_or(Value::Null);
            let port = v["m"].as_u64().and_then(|p| u16::try_from(p).ok()).unwrap_or(0);
            if v["ev"] == "closed" {
                if lock(&host.matches).remove(&port).is_some() {
                    node.on_exit(port, Exit { code: v["code"].as_i64().map(|c| c as i32), signal: None });
                }
                return;
            }
            let tags = lock(&host.matches).get(&port).cloned().unwrap_or_else(|| json!({}));
            event(&node, port, &tags, v, line);
        });
        host.out.store(true, Ordering::SeqCst);
        let exit = host.process.exit();
        let left: Vec<u16> = lock(&host.matches).drain().map(|(p, _)| p).collect();
        emit(if left.is_empty() { "info" } else { "error" }, "relay_host_ended", json!({"code": exit.code, "signal": exit.signal, "matches": left.len()}));
        for port in left {
            node.on_exit(port, exit);
        }
    });
    Ok(h)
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
fn spawn(
    cfg: &config::Relay,
    port: u16,
    max_players: i32,
    game_id: u64,
    tick_dir: Option<&Path>,
) -> io::Result<(Arc<Ctl>, Pipes, u32)> {
    let mut cmd = Command::new(&cfg.command);
    cmd.args(&cfg.args)
        .args(["--managed", "--port", &port.to_string(), "--max-players", &max_players.to_string()])
        .envs(&cfg.env);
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
    let (p, out, err) = Process::new(&mut cmd)?;
    let pid = p.pid();
    Ok((Arc::new(Ctl::Own(OwnCtl(p))), Some((out, err)), pid))
}

/// One thread forwards stderr as relay_log; the other reads stdout events, then reaps. A host has its own two
/// (`host`): there the match opens now.
pub fn watch(node: Arc<Node>, port: u16, tags: Value, pipes: Pipes, ctl: Arc<Ctl>) {
    if let Ctl::Hosted { host, open, .. } = &*ctl {
        lock(&host.matches).insert(port, tags);
        // Gone, or ending right now: the reader may have been past this match already.
        if (!send(&ctl, open) || host.out.load(Ordering::SeqCst)) && lock(&host.matches).remove(&port).is_some() {
            host.out.store(true, Ordering::SeqCst);
            node.on_exit(port, Exit { code: None, signal: None });
        }
        return;
    }
    let Some((out, err)) = pipes else { return };
    let log_tags = tags.clone();
    thread::spawn(move || {
        lines(err, |line| {
            let mut ev = log_tags.clone();
            ev["line"] = Value::String(line);
            emit("info", "relay_log", ev);
        })
    });
    thread::spawn(move || {
        lines(out, |line| event(&node, port, &tags, serde_json::from_str(&line).unwrap_or(Value::Null), line));
        if let Ctl::Own(OwnCtl(p)) = &*ctl {
            node.on_exit(port, p.exit());
        }
    });
}

/// One stdout line of the relay for the match on `port`.
fn event(node: &Arc<Node>, port: u16, tags: &Value, v: Value, line: String) {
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
    match ctl {
        Ctl::Own(OwnCtl(p)) => p.send(line),
        Ctl::Hosted { host, port, .. } => {
            let mut line = line.clone();
            line["m"] = json!(port);
            host.process.send(&line)
        }
    }
}

/// `stop`, then EOF; killed if still running after 5 s. In a host only this match stops: one that does not
/// within 10 s marks its host, which gets no more matches (the others on it may be fine).
pub fn stop(ctl: Arc<Ctl>) {
    // The timer starts first: a write to a hung relay's full pipe blocks until the kill.
    let killer = ctl.clone();
    thread::spawn(move || match &*killer {
        Ctl::Own(_) => {
            thread::sleep(KILL_AFTER);
            kill(&killer);
        }
        Ctl::Hosted { host, port, .. } => {
            thread::sleep(KILL_AFTER * 2);
            if lock(&host.matches).contains_key(port) && !host.out.swap(true, Ordering::SeqCst) {
                emit("error", "relay_host_stuck", json!({"pid": host.process.pid(), "port": port}));
            }
        }
    });
    send(&ctl, &json!({"cmd": "stop"}));
    if let Ctl::Own(OwnCtl(p)) = &*ctl {
        lock(&p.stdin).take();
    }
}

/// It never got ready.
pub fn kill(ctl: &Ctl) {
    match ctl {
        Ctl::Own(OwnCtl(p)) => p.kill(),
        Ctl::Hosted { host, .. } => {
            host.out.store(true, Ordering::SeqCst);
            send(ctl, &json!({"cmd": "stop"}));
        }
    }
}
