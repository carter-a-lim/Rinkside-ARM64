//! TickLog.cs: what the relay received and sent in one match, one JSON object per line in
//! `<dir>/tick-<game>-<utc yyyyMMdd-HHmmss>-<port>.jsonl`, each `{"t":<ms>,"k":<kind>,...}`.
//! NHL_DEDICATED_TICKLOG=<dir> turns it on, _SAMPLE (0-1) logs that share of matches, _DAYS
//! (default 14) deletes older logs as one starts. Callers only queue (up to MAX_QUEUED, extras are
//! dropped and counted); a writer thread writes, so the tick never waits on a disk.

use crate::json::{self, Obj};
use crate::protocol::reliable::Clock;
use base64::Engine;
use std::collections::VecDeque;
use std::io::Write;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime};

pub const MAX_QUEUED: usize = 8192;

struct Shared {
    queue: Mutex<VecDeque<(f64, String)>>,
    closing: AtomicBool,
    failed: AtomicBool,
    dropped: AtomicI64,
    error: Mutex<Option<String>>,
}

pub struct TickLog {
    shared: Arc<Shared>,
    clock: Clock,
    writer: Mutex<Option<thread::JoinHandle<()>>>,
    pub path: PathBuf,
}

pub fn b64(b: &[u8]) -> String {
    base64::engine::general_purpose::STANDARD.encode(b)
}

/// A random double in [0, 1) for the sample share.
fn random() -> f64 {
    let mut b = [0u8; 8];
    let _ = getrandom::fill(&mut b);
    (u64::from_le_bytes(b) >> 11) as f64 / (1u64 << 53) as f64
}

impl TickLog {
    /// `dir`: a hosted match's own; else the environment's.
    pub fn open(dir: Option<PathBuf>, game: u64, port: u16, max: usize, tps: u32, clock: Clock) -> Option<TickLog> {
        let dir = dir.or_else(|| std::env::var("NHL_DEDICATED_TICKLOG").ok().filter(|d| !d.is_empty()).map(PathBuf::from))?;
        let sample = std::env::var("NHL_DEDICATED_TICKLOG_SAMPLE").ok().and_then(|s| s.trim().parse::<f64>().ok()).unwrap_or(1.0);
        let days = std::env::var("NHL_DEDICATED_TICKLOG_DAYS").ok().and_then(|s| s.trim().parse::<i64>().ok()).unwrap_or(14);
        if random() >= sample {
            return None;
        }
        let stamp = chrono::Utc::now().format("%Y%m%d-%H%M%S");
        let path = dir.join(format!("tick-{game}-{stamp}-{port}.jsonl"));
        let shared = Arc::new(Shared { queue: Mutex::default(), closing: AtomicBool::new(false), failed: AtomicBool::new(false), dropped: AtomicI64::new(0), error: Mutex::new(None) });
        let log = TickLog { shared: shared.clone(), clock, writer: Mutex::new(None), path: path.clone() };
        let unix = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).unwrap().as_millis() as i64 - clock.ms();
        log.write(Obj::new().str("k", "setup").int("game", game).int("port", port).int("max", max as i64).int("tps", tps).int("unix_ms", unix));
        let h = thread::Builder::new().name("TickLog".into()).spawn(move || write_loop(shared, dir, days, path)).unwrap();
        *log.writer.lock().unwrap() = Some(h);
        Some(log)
    }

    /// Any line: an object whose first field is "k".
    pub fn write(&self, line: Obj) {
        let s = &self.shared;
        let mut q = s.queue.lock().unwrap();
        if s.closing.load(Ordering::SeqCst) || s.failed.load(Ordering::SeqCst) || q.len() >= MAX_QUEUED {
            s.dropped.fetch_add(1, Ordering::Relaxed);
        } else {
            q.push_back((json::round1(self.clock.ms_f()), line.done()));
        }
    }

    pub fn dropped(&self) -> i64 {
        self.shared.dropped.load(Ordering::Relaxed)
    }

    /// The end line goes last and is on disk when this returns (a managed relay exits right after).
    pub fn close(&self) {
        let s = &self.shared;
        if s.closing.load(Ordering::SeqCst) {
            return;
        }
        let end = Obj::new().str("k", "end").int("dropped", self.dropped()).done();
        s.queue.lock().unwrap().push_back((json::round1(self.clock.ms_f()), end));
        s.closing.store(true, Ordering::SeqCst);
        if let Some(h) = self.writer.lock().unwrap().take() {
            let deadline = std::time::Instant::now() + Duration::from_secs(1);
            while !h.is_finished() && std::time::Instant::now() < deadline {
                thread::sleep(Duration::from_millis(5));
            }
        }
    }

    pub fn error(&self) -> Option<String> {
        self.shared.error.lock().unwrap().clone()
    }
}

fn write_loop(s: Arc<Shared>, dir: PathBuf, days: i64, path: PathBuf) {
    let run = || -> std::io::Result<()> {
        std::fs::create_dir_all(&dir)?;
        delete_old(&dir, days);
        let mut f = std::io::BufWriter::new(std::fs::File::create(&path)?);
        loop {
            // Read before draining: a line queued before close is still written.
            let closing = s.closing.load(Ordering::SeqCst);
            let lines: Vec<(f64, String)> = s.queue.lock().unwrap().drain(..).collect();
            for (t, json) in lines {
                write!(f, "{{\"t\":{},{}\n", json::num(t), &json[1..])?;
            }
            f.flush()?;
            if closing {
                return Ok(());
            }
            thread::sleep(Duration::from_millis(100));
        }
    };
    if let Err(e) = run() {
        *s.error.lock().unwrap() = Some(e.to_string());
        s.failed.store(true, Ordering::SeqCst);
        let mut q = s.queue.lock().unwrap();
        s.dropped.fetch_add(q.len() as i64, Ordering::Relaxed);
        q.clear();
    }
}

fn delete_old(dir: &std::path::Path, days: i64) {
    // Under a day would delete the open logs of matches still running.
    let cutoff = SystemTime::now() - Duration::from_secs(days.max(1) as u64 * 86400);
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let name = e.file_name().to_string_lossy().to_string();
        if !(name.starts_with("tick-") && name.ends_with(".jsonl")) {
            continue;
        }
        if e.metadata().and_then(|m| m.modified()).is_ok_and(|m| m < cutoff) {
            let _ = std::fs::remove_file(e.path());
        }
    }
}
