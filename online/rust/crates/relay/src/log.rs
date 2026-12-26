//! The relay's log as NLog wrote it: levels by NLog ordinal (0 Trace .. 5 Fatal, 6 Off) and
//! the layout `[longdate][file(line)][LEVEL]: message`, to stdout (standalone, plus
//! `logs/server-<date>.log` beside the exe) or stderr (managed).

use std::io::Write;
use std::path::PathBuf;
use std::sync::atomic::{AtomicU8, Ordering};
use std::cell::Cell;
use std::sync::mpsc::SyncSender;
use std::sync::Mutex;

#[derive(Clone, Copy, PartialEq, PartialOrd, Debug)]
pub enum Level {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
}

static MIN: AtomicU8 = AtomicU8::new(2);

struct Sink {
    stderr: bool,
    /// A host's: written by a thread of its own.
    queue: Option<SyncSender<String>>,
    dir: Option<PathBuf>,
    file: Option<(String, std::fs::File)>,
}

static SINK: Mutex<Sink> = Mutex::new(Sink { stderr: true, queue: None, dir: None, file: None });

/// `ordinal` 0-6 (6: off). `file_dir`: write `<dir>/logs/server-<date>.log` too.
pub fn setup(ordinal: u8, stderr: bool, file_dir: Option<PathBuf>) {
    MIN.store(ordinal, Ordering::Relaxed);
    let mut s = SINK.lock().unwrap();
    s.stderr = stderr;
    s.dir = file_dir;
}

/// Lines go here from now on (dropped when it is full), each with its match's port in front.
pub fn queue(to: SyncSender<String>) {
    SINK.lock().unwrap().queue = Some(to);
}

thread_local! {
    /// The match this thread works for, in a host (0: none).
    static TAG: Cell<u16> = const { Cell::new(0) };
}

pub fn tag(port: u16) {
    TAG.set(port);
}

/// A thread that logs for the match with this port.
pub fn tagged(port: u16, name: &str, f: impl FnOnce() + Send + 'static) -> std::thread::JoinHandle<()> {
    std::thread::Builder::new().name(name.into()).spawn(move || {
        tag(port);
        f()
    }).unwrap()
}

/// A thread that logs for the same match as this one.
pub fn spawn(name: &str, f: impl FnOnce() + Send + 'static) -> std::thread::JoinHandle<()> {
    tagged(TAG.get(), name, f)
}

pub fn enabled(level: Level) -> bool {
    level as u8 >= MIN.load(Ordering::Relaxed)
}

pub fn write(level: Level, file: &str, line: u32, msg: std::fmt::Arguments) {
    if !enabled(level) {
        return;
    }
    let now = chrono::Local::now();
    let name = file.rsplit(['/', '\\']).next().unwrap_or(file);
    let lv = match level {
        Level::Trace => "TRACE",
        Level::Debug => "DEBUG",
        Level::Info => "INFO",
        Level::Warn => "WARN",
        Level::Error => "ERROR",
    };
    // NLog's longdate, yyyy-MM-dd HH:mm:ss.ffff (chrono has no 4-digit fraction).
    let frac = chrono::Timelike::nanosecond(&now) % 1_000_000_000 / 100_000;
    let text = format!("[{}.{frac:04}][{name}({line})][{lv}]: {msg}\n", now.format("%Y-%m-%d %H:%M:%S"));
    let mut s = SINK.lock().unwrap();
    if let Some(q) = &s.queue {
        let _ = q.try_send(format!("{}|{text}", TAG.get()));
    } else if s.stderr {
        let _ = std::io::stderr().write_all(text.as_bytes());
    } else {
        let _ = std::io::stdout().write_all(text.as_bytes());
    }
    if let Some(dir) = s.dir.clone() {
        let date = now.format("%Y-%m-%d").to_string();
        if s.file.as_ref().is_none_or(|(d, _)| *d != date) {
            let logs = dir.join("logs");
            let _ = std::fs::create_dir_all(&logs);
            s.file = std::fs::OpenOptions::new().create(true).append(true).open(logs.join(format!("server-{date}.log"))).ok().map(|f| (date, f));
        }
        if let Some((_, f)) = s.file.as_mut() {
            let _ = f.write_all(text.as_bytes());
        }
    }
}

#[macro_export]
macro_rules! log {
    ($level:expr, $($arg:tt)*) => {
        if $crate::log::enabled($level) {
            $crate::log::write($level, file!(), line!(), format_args!($($arg)*))
        }
    };
}
