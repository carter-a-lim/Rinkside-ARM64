//! The relay under test as a child process: managed (`--managed`, JSON lines on stdin/stdout,
//! the log on stderr) or the standalone positional CLI. Killed when dropped, so a failed check
//! never leaves one running.

use std::collections::VecDeque;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{Ipv4Addr, TcpListener, UdpSocket};
use std::path::PathBuf;
use std::process::{Child, ChildStdin, Command, Stdio};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant};

/// --env K=V from the command line: set for every relay the harness starts (before a check's own).
pub static EXTRA_ENV: std::sync::OnceLock<Vec<(String, String)>> = std::sync::OnceLock::new();

#[derive(Clone)]
pub struct Exe {
    pub path: PathBuf,
}

impl Exe {
    pub fn command(&self) -> Command {
        Command::new(&self.path)
    }
}

#[derive(Default)]
struct Lines {
    queue: VecDeque<String>,
    all: Vec<String>,
    /// The code a host gave for the end of its match.
    match_closed: Option<i32>,
    closed: bool,
}

#[derive(Default, Clone)]
pub struct Pipe(Arc<(Mutex<Lines>, Condvar)>);

impl Pipe {
    fn read(&self, r: impl Read + Send + 'static) {
        let p = self.clone();
        thread::spawn(move || {
            let mut r = BufReader::new(r);
            let mut buf = Vec::new();
            while matches!(r.read_until(b'\n', &mut buf), Ok(n) if n > 0) {
                let line = unhosted(String::from_utf8_lossy(&buf).trim_end());
                buf.clear();
                let mut l = p.0 .0.lock().unwrap();
                // A host's word for a relay's exit, no line of the relay's.
                if line.starts_with(r#"{"ev":"closed""#) {
                    l.match_closed = line.rsplit(':').next().and_then(|c| c.trim_end_matches('}').parse().ok()).or(Some(-1));
                    continue;
                }
                l.queue.push_back(line.clone());
                l.all.push(line);
                p.0 .1.notify_all();
            }
            p.0 .0.lock().unwrap().closed = true;
            p.0 .1.notify_all();
        });
    }

    /// The next line within `timeout` (None: none, or the pipe closed).
    pub fn next(&self, timeout: Duration) -> Option<String> {
        let deadline = Instant::now() + timeout;
        let mut l = self.0 .0.lock().unwrap();
        loop {
            if let Some(line) = l.queue.pop_front() {
                return Some(line);
            }
            let left = deadline.checked_duration_since(Instant::now())?;
            if l.closed {
                return None;
            }
            l = self.0 .1.wait_timeout(l, left).unwrap().0;
        }
    }

    pub fn all(&self) -> Vec<String> {
        self.0 .0.lock().unwrap().all.clone()
    }

}

pub struct Relay {
    pub child: Child,
    pub port: u16,
    pub out: Pipe,
    pub err: Pipe,
    stdin: Option<ChildStdin>,
    pub started: Instant,
    /// `--hosted`: a `--host` process with this one match.
    hosted: bool,
}

/// `--hosted`: managed relays run in a host (relay/src/host.rs) instead of a process of their own.
pub static HOSTED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

/// A host's line as the match's own relay would write it.
fn unhosted(line: &str) -> String {
    match line.strip_prefix("{\"m\":").and_then(|r| r.split_once(',')) {
        Some((_, rest)) => format!("{{{rest}"),
        None => line.split_once('|').filter(|(p, _)| p.parse::<u16>().is_ok()).map_or(line, |(_, l)| l).to_string(),
    }
}

impl Relay {
    pub fn spawn(exe: &Exe, args: &[String], env: &[(&str, String)], port: u16) -> Relay {
        Relay::spawn_dir(exe, args, env, None, port)
    }

    pub fn spawn_dir(exe: &Exe, args: &[String], env: &[(&str, String)], dir: Option<&std::path::Path>, port: u16) -> Relay {
        Relay::spawn_with(exe, args, env, dir, port, false)
    }

    /// In a process group of its own, so Ctrl+C can be sent to it alone (see checks/ctrlc.rs).
    pub fn spawn_group(exe: &Exe, args: &[String], env: &[(&str, String)], port: u16) -> Relay {
        Relay::spawn_with(exe, args, env, None, port, true)
    }

    fn spawn_with(exe: &Exe, args: &[String], env: &[(&str, String)], dir: Option<&std::path::Path>, port: u16, group: bool) -> Relay {
        let mut cmd = exe.command();
        if group {
            #[cfg(windows)]
            std::os::windows::process::CommandExt::creation_flags(&mut cmd, 0x200); // CREATE_NEW_PROCESS_GROUP
            #[cfg(unix)]
            std::os::unix::process::CommandExt::process_group(&mut cmd, 0);
        }
        if let Some(d) = dir {
            cmd.current_dir(d);
        }
        cmd.args(args).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped());
        cmd.env("NHL_DEDICATED_BIND", "127.0.0.1");
        for (k, v) in EXTRA_ENV.get().into_iter().flatten() {
            cmd.env(k, v);
        }
        for (k, v) in env {
            cmd.env(k, v);
        }
        let started = Instant::now();
        let mut child = cmd.spawn().unwrap_or_else(|e| panic!("start {}: {e}", exe.path.display()));
        let (out, err) = (Pipe::default(), Pipe::default());
        out.read(child.stdout.take().unwrap());
        err.read(child.stderr.take().unwrap());
        let stdin = child.stdin.take();
        Relay { child, port, out, err, stdin, started, hosted: false }
    }

    /// `--managed --port P --max-players M [--game-id G]` plus `extra` flags.
    pub fn managed(exe: &Exe, port: u16, max: u32, game: u64, env: &[(&str, String)], extra: &[&str]) -> Relay {
        if extra.is_empty() && HOSTED.load(std::sync::atomic::Ordering::Relaxed) {
            let mut r = Relay::spawn(exe, &["--host".to_string()], env, port);
            r.hosted = true;
            r.cmd(&format!(r#"{{"cmd":"open","max_players":{max},"game_id":{game}}}"#));
            return r;
        }
        let mut args: Vec<String> = ["--managed", "--port", &port.to_string(), "--max-players", &max.to_string()].iter().map(|s| s.to_string()).collect();
        if game > 0 {
            args.extend(["--game-id".to_string(), game.to_string()]);
        }
        args.extend(extra.iter().map(|s| s.to_string()));
        Relay::spawn(exe, &args, env, port)
    }

    /// A managed relay that said ready; panics otherwise (the check fails).
    pub fn ready(exe: &Exe, max: u32, game: u64, env: &[(&str, String)]) -> Relay {
        let port = free_port();
        let mut r = Relay::managed(exe, port, max, game, env, &[]);
        let first = r.out.next(Duration::from_secs(15));
        if first.as_deref() != Some(&format!("{{\"ev\":\"ready\",\"port\":{port}}}")) {
            let _ = r.child.kill();
            panic!("relay not ready: {first:?}; log: {:?}", r.err.all().iter().rev().take(5).collect::<Vec<_>>());
        }
        r
    }

    pub fn cmd(&mut self, line: &str) {
        let line = if self.hosted && line.starts_with('{') { format!("{{\"m\":{},{}", self.port, &line[1..]) } else { line.to_string() };
        if let Some(w) = self.stdin.as_mut() {
            let _ = writeln!(w, "{line}").and_then(|_| w.flush());
        }
    }

    pub fn close_stdin(&mut self) {
        self.stdin.take();
    }

    /// The first stdout line matching `pred` within `timeout`; lines before it are skipped.
    pub fn expect(&self, timeout: Duration, pred: impl Fn(&str) -> bool) -> Option<String> {
        let deadline = Instant::now() + timeout;
        while let Some(left) = deadline.checked_duration_since(Instant::now()) {
            match self.out.next(left) {
                Some(l) if pred(&l) => return Some(l),
                Some(_) => {}
                None => return None,
            }
        }
        None
    }

    pub fn wait_exit(&mut self, timeout: Duration) -> Option<i32> {
        let deadline = Instant::now() + timeout;
        loop {
            // A host outlives its matches: it ends with its input.
            let closed = self.out.0 .0.lock().unwrap().match_closed.filter(|_| self.hosted);
            if closed.is_some() {
                self.stdin.take();
            }
            if let Ok(Some(s)) = self.child.try_wait() {
                return Some(s.code().map_or(-1, |c| if c == 0 { closed.unwrap_or(0) } else { c }));
            }
            if Instant::now() > deadline {
                return None;
            }
            thread::sleep(Duration::from_millis(10));
        }
    }

    pub fn log_has(&self, needle: &str) -> bool {
        self.err.all().iter().chain(self.out.all().iter()).any(|l| l.contains(needle))
    }

    pub fn log(&self) -> Vec<String> {
        let mut v = self.out.all();
        v.extend(self.err.all());
        v
    }

    /// Ends it the way the node does: `stop`, then waits for the exit (killed after 5 s).
    pub fn stop(&mut self) -> Option<i32> {
        self.cmd(r#"{"cmd":"stop"}"#);
        let code = self.wait_exit(Duration::from_secs(5));
        if code.is_none() {
            let _ = self.child.kill();
        }
        code
    }

    pub fn pid(&self) -> u32 {
        self.child.id()
    }
}

impl Drop for Relay {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

/// A port free for both UDP and TCP on 127.0.0.1: the relay's observer stream listens on the
/// same TCP port number.
pub fn free_port() -> u16 {
    loop {
        let tcp = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let port = tcp.local_addr().unwrap().port();
        if UdpSocket::bind((Ipv4Addr::LOCALHOST, port)).is_ok() {
            return port;
        }
    }
}
