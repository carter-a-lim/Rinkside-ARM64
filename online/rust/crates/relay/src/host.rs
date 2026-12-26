//! `rinkside-relay --host [--log-level n]`: many matches in one process, each what `--managed` runs in a process of
//! its own. Contract B's lines with the match's port first: `{"m":17600,"cmd":"open","max_players":2,"game_id":7,
//! "ticklog":"<dir>"}` then its commands; events the same way, and `{"m":17600,"ev":"closed","code":0}` (3: the port
//! is taken) in place of its exit. Log lines on stderr start with `<port>|`. End of input stops every match.
//!
//! One thread runs every match's ticks. The 33 ms are cut into SLICES and each match keeps one, the emptiest when it
//! opened: a slice's matches run on one wake, and no two slices compete. Nothing on that thread may wait: output is
//! queued for a writer thread, and a match that ends is taken down on a thread of its own.

use crate::dedicated::{Dedicated, Events, Handle, Options};
use crate::json;
use crate::log::{self, Level};
use crate::managed::{self, Command};
use crate::telemetry::sink::{self, Piped, Uploader};
use serde_json::Value;
use std::collections::HashMap;
use std::io::{BufRead, Write};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, SyncSender};
use std::sync::{Mutex, OnceLock};
use std::thread;
use std::time::{Duration, Instant};

const TPS: u32 = 30;
const SLICES: usize = 16;
const QUEUED_LINES: usize = 1 << 16;

static OUT: OnceLock<SyncSender<String>> = OnceLock::new();
static PIPED: AtomicBool = AtomicBool::new(false);
/// The open matches by port, with their game ids (telemetry lines name the game).
static MATCHES: Mutex<Option<HashMap<u16, (u64, Handle)>>> = Mutex::new(None);

/// A line for the parent. Dropped once 65,536 wait: a parent that stopped reading must not stop the matches.
fn out(line: String) {
    if let Some(o) = OUT.get() {
        let _ = o.try_send(line);
    }
}

/// An event object as `--managed` writes it, with its match in front.
fn emit(port: u16, event: &str) {
    out(format!("{{\"m\":{port},{}\n", &event[1..]));
}

fn telemetry(line: &str) {
    let game = line.split_once("\"game\":").and_then(|(_, r)| r.split(|c: char| !c.is_ascii_digit()).next()).and_then(|g| g.parse::<u64>().ok());
    let port = MATCHES.lock().unwrap().as_ref().and_then(|m| m.iter().find(|(_, v)| Some(v.0) == game).map(|(p, _)| *p));
    if let Some(p) = port {
        emit(p, &format!(r#"{{"ev":"telemetry","line":{}}}"#, json::string(line)));
    }
}

/// A queue whose lines a thread writes, as many as wait with one flush.
fn writer(name: &str, mut to: impl Write + Send + 'static) -> (SyncSender<String>, thread::JoinHandle<()>) {
    let (tx, rx) = mpsc::sync_channel::<String>(QUEUED_LINES);
    let h = thread::Builder::new().name(name.into()).spawn(move || {
        while let Ok(line) = rx.recv() {
            let mut text = line;
            while let Ok(more) = rx.try_recv() {
                text.push_str(&more);
            }
            let _ = to.write_all(text.as_bytes()).and_then(|_| to.flush());
        }
    }).unwrap();
    (tx, h)
}

fn open(port: u16, v: &Value, add: &mpsc::Sender<Dedicated>) -> Result<(), i32> {
    let max = v["max_players"].as_u64().filter(|m| (1..=12).contains(m)).ok_or(managed::EXIT_BAD_ARGS)? as usize;
    let game = v["game_id"].as_u64().unwrap_or(0);
    if MATCHES.lock().unwrap().as_ref().is_some_and(|m| m.contains_key(&port)) {
        return Err(managed::EXIT_BIND_FAILED);
    }
    let options = Options { ticklog: v["ticklog"].as_str().map(Into::into) };
    let hello: crate::observer::stream::HelloFn = Box::new(move |name, ip| emit(port, &managed::observer_hello(name, ip)));
    let (mut d, h) = Dedicated::new(TPS, max, port, false, game, Some(hello), options).map_err(|e| {
        crate::log!(Level::Error, "UDP bind on port {port} failed: {e}");
        managed::EXIT_BIND_FAILED
    })?;
    managed::mid_match(&h, move |line| emit(port, line));
    MATCHES.lock().unwrap().get_or_insert_with(HashMap::new).insert(port, (game, h));
    d.start_hosted(Events {
        leaving: Box::new(move |slot| emit(port, &managed::player_leaving(slot))),
        play_started: Box::new(move || emit(port, managed::PLAY_STARTED)),
        joined: Box::new(move |name, slot| emit(port, &managed::joined(name, slot))),
        stopped: Box::new(move || emit(port, managed::STOPPED)),
    });
    emit(port, &managed::ready(port));
    crate::log!(Level::Info, "Hosted relay: max players {max}, port {port}");
    let _ = add.send(d);
    Ok(())
}

/// The match is over: its players hear it, its files close, then its port is free.
fn close(d: Dedicated) {
    let port = d.port();
    log::tagged(port, "MatchEnd", move || {
        d.end_hosted();
        if PIPED.load(Ordering::Relaxed) {
            sink::hand_over(telemetry);
        }
        MATCHES.lock().unwrap().as_mut().and_then(|m| m.remove(&port));
        emit(port, r#"{"ev":"closed","code":0}"#);
    });
}

struct Slice {
    due: Instant,
    matches: Vec<Dedicated>,
}

fn ticks(rx: Receiver<Dedicated>) {
    let period = Duration::from_secs(1) / TPS;
    let start = Instant::now();
    let mut slices: Vec<Slice> = (0..SLICES).map(|k| Slice { due: start + period * k as u32 / SLICES as u32, matches: vec![] }).collect();
    let mut open = true;
    loop {
        let next = slices.iter().enumerate().filter(|(_, s)| !s.matches.is_empty()).min_by_key(|(_, s)| s.due).map(|(k, s)| (k, s.due));
        let got = match next {
            None if !open => return,
            None => rx.recv().map_err(|_| RecvTimeoutError::Disconnected),
            Some((_, due)) if open => match due.checked_duration_since(Instant::now()) {
                Some(d) => rx.recv_timeout(d),
                None => Err(RecvTimeoutError::Timeout),
            },
            Some((_, due)) => {
                thread::sleep(due.saturating_duration_since(Instant::now()));
                Err(RecvTimeoutError::Timeout)
            }
        };
        match (got, next) {
            (Ok(d), _) => {
                let s = slices.iter_mut().min_by_key(|s| s.matches.len()).unwrap();
                if s.matches.is_empty() {
                    let now = Instant::now();
                    while s.due < now {
                        s.due += period;
                    }
                }
                s.matches.push(d);
            }
            (Err(RecvTimeoutError::Disconnected), _) => open = false,
            (Err(RecvTimeoutError::Timeout), Some((k, due))) => {
                let s = &mut slices[k];
                let mut i = 0;
                while i < s.matches.len() {
                    log::tag(s.matches[i].port());
                    if s.matches[i].hosted_tick(due) {
                        i += 1;
                    } else {
                        close(s.matches.swap_remove(i));
                    }
                }
                log::tag(0);
                // After a stall the missed ticks run back to back, as tick_clock's DefaultLoop.
                s.due += period;
            }
            (Err(RecvTimeoutError::Timeout), None) => {}
        }
    }
}

pub fn run(args: &[String]) -> i32 {
    let level = match args {
        [_] => 2,
        [_, l, n] if l == "--log-level" && n.parse::<u8>().is_ok_and(|n| n <= 6) => n.parse().unwrap(),
        _ => {
            eprintln!("ERROR: --host takes only --log-level 0-6");
            return managed::EXIT_BAD_ARGS;
        }
    };
    let (err, _) = writer("LogWriter", std::io::stderr());
    log::setup(level, true, None);
    log::queue(err);
    let (tx, written) = writer("EventWriter", std::io::stdout());
    let _ = OUT.set(tx);
    // Test only, as in managed.rs.
    let posted = std::env::var("NHL_DEDICATED_TELEMETRY_URL").ok().filter(|u| !u.is_empty())
        .map(|url| Uploader::start(&url, std::env::var("NHL_DEDICATED_TELEMETRY_KEY").unwrap_or_default()));
    let piped = (posted.is_none() && std::env::var("NHL_DEDICATED_TELEMETRY_STDOUT").is_ok_and(|v| v == "1")).then(|| Piped::start(telemetry));
    PIPED.store(piped.is_some(), Ordering::Relaxed);
    let (add, rx) = mpsc::channel();
    let ticker = thread::Builder::new().name("Ticks".into()).spawn(move || ticks(rx)).unwrap();
    for line in std::io::stdin().lock().lines() {
        let Ok(line) = line else { break };
        let v: Value = serde_json::from_str(&line).unwrap_or(Value::Null);
        let Some(port) = v["m"].as_u64().and_then(|p| u16::try_from(p).ok()).filter(|p| *p > 0) else {
            out("{\"ev\":\"error\",\"msg\":\"expected an object with m, a port\"}\n".into());
            continue;
        };
        log::tag(port);
        if v["cmd"] == "open" {
            if let Err(code) = open(port, &v, &add) {
                emit(port, &format!(r#"{{"ev":"closed","code":{code}}}"#));
            }
        } else {
            let h = MATCHES.lock().unwrap().as_ref().and_then(|m| m.get(&port).map(|x| x.1.clone()));
            match (h, managed::command(&line)) {
                (None, _) => emit(port, r#"{"ev":"error","msg":"no such match"}"#),
                (Some(h), Command::Stop) => h.stop(),
                (Some(h), c) => managed::act(&h, c, &|l| emit(port, l)),
            }
        }
        log::tag(0);
    }
    // The parent closed the pipe or died: no match outlives it.
    for (_, h) in MATCHES.lock().unwrap().iter().flatten().map(|(p, m)| (p, &m.1)) {
        h.stop();
    }
    let by = Instant::now() + managed::STOP_GRACE;
    while MATCHES.lock().unwrap().as_ref().is_some_and(|m| !m.is_empty()) && Instant::now() < by {
        thread::sleep(Duration::from_millis(5));
    }
    let code = if MATCHES.lock().unwrap().as_ref().is_none_or(|m| m.is_empty()) { managed::EXIT_OK } else { managed::EXIT_STOP_TIMEOUT };
    drop(add);
    let _ = ticker;
    if let Some((h, end)) = posted {
        Uploader::end(h, end);
    }
    if let Some(p) = piped {
        p.end();
    }
    // The writer cannot be joined (OUT is static): give what is queued a moment.
    let _ = written;
    thread::sleep(Duration::from_millis(50));
    code
}
