//! rinkside-relay: RinkSide's Zamboni game relay, a drop-in for ZamboniDedicated (Program.cs).
//! `--managed ...` runs under rinkside-node (managed.rs); otherwise the positional standalone CLI
//! `tps maxClients port logLevel standalone` (defaults 30 12 6767 2 true).

mod ctrlc;
mod dedicated;
mod host;
mod json;
mod lagsim;
mod log;
mod managed;
mod observer;
mod player;
mod protocol;
mod sync_vote;
mod telemetry;
mod tick_clock;
mod ticklog;

use dedicated::{Dedicated, Events};
use std::sync::{Arc, Condvar, Mutex};

const LEVELS: [&str; 7] = ["Trace", "Debug", "Info", "Warn", "Error", "Fatal", "Off"];

fn main() {
    // glibc gives each thread a heap of its own (up to 8 a core) that keeps what the thread freed: a relay has about
    // ten threads, a server hundreds of relays, and no thread allocates enough to wait for another.
    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    // SAFETY: called before any other thread exists; it only sets a glibc malloc parameter.
    unsafe {
        libc::mallopt(libc::M_ARENA_MAX, 1);
    }
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.first().map(|a| a.as_str()) == Some("--managed") {
        let code = managed::run(&args);
        // Detached threads (receive, observers) must not hold the exit.
        std::process::exit(code);
    }
    if args.first().map(|a| a.as_str()) == Some("--host") {
        std::process::exit(host::run(&args));
    }
    // .NET int.TryParse and bool.TryParse allow surrounding white space.
    let num = |i: usize| args.get(i).map(|a| a.trim().parse::<i64>().ok());
    let mut tps = 30i64;
    let mut max = 12i64;
    let mut port = 6767i64;
    let mut level = 2u8;
    let mut standalone = true;
    if let Some(v) = num(0) {
        match v.filter(|v| *v > 0 && *v <= i32::MAX as i64) {
            Some(v) => tps = v,
            None => return println!("ERROR: tick rate must be a positive number, got '{}'", args[0]),
        }
    }
    if let Some(v) = num(1) {
        match v.filter(|v| *v > 0 && *v <= i32::MAX as i64) {
            Some(v) => max = v,
            None => return println!("ERROR: max players must be a positive number, got '{}'", args[1]),
        }
    }
    if let Some(v) = num(2) {
        match v.filter(|v| (1..=65535).contains(v)) {
            Some(v) => port = v,
            None => return println!("ERROR: port is not valid, got '{}'", args[2]),
        }
    }
    if let Some(v) = num(3) {
        match v.filter(|v| (0..=6).contains(v)) {
            Some(v) => level = v as u8,
            None => return println!("ERROR: LogLevel must be 0-6, got '{}'", args[3]),
        }
    }
    if let Some(s) = args.get(4) {
        match s.trim().to_ascii_lowercase().as_str() {
            "true" => standalone = true,
            "false" => standalone = false,
            _ => return println!("ERROR: Invalid standalone (true/false)"),
        }
    }
    // NLog's file target resolves logs/ against the exe's folder.
    let exe_dir = std::env::current_exe().ok().and_then(|p| p.parent().map(|d| d.to_path_buf()));
    log::setup(level, false, exe_dir);
    let (relay, handle) = match Dedicated::new(tps as u32, max as usize, port as u16, standalone, 0, None, Default::default()) {
        Ok(r) => r,
        Err(e) => {
            crate::log!(log::Level::Error, "UDP bind on port {port} failed: {e}");
            std::process::exit(1);
        }
    };
    println!("Starting Dedicated with Parameters: TPS: {tps}, MaxClients: {max}, Port: {port}, LogLevel: {}, Standalone: {}", LEVELS[level as usize], if standalone { "True" } else { "False" });
    let done = Arc::new((Mutex::new(false), Condvar::new()));
    let d = done.clone();
    let main_thread = relay.start(Events {
        // Standalone relays have nobody to tell (and positional standalone=false subscribes none).
        leaving: Box::new(|_| {}),
        play_started: Box::new(|| {}),
        joined: Box::new(|_, _| {}),
        stopped: Box::new(move || {
            *d.0.lock().unwrap() = true;
            d.1.notify_all();
        }),
    });
    ctrlc::on_interrupt(move || handle.stop());
    let _g = done.1.wait_while(done.0.lock().unwrap(), |s| !*s).unwrap();
    println!("Shutting down...");
    // C# ends when its (foreground) tick thread has logged "Server stopped"; that is within ~1 s.
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(3);
    while !main_thread.is_finished() && std::time::Instant::now() < deadline {
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
    std::process::exit(0);
}
